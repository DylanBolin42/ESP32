#!/usr/bin/env python3
"""
ESP32-S3 Touch AMOLED 1.8 模块烧录工具
支持TUI界面选择模块、检查依赖、下载文件、烧录固件
"""

import json
import os
import sys
import time
import subprocess
import requests
import hashlib
from pathlib import Path
from typing import Dict, List, Set, Optional, Tuple
from dataclasses import dataclass, field

# 检查依赖库
try:
    import textual
    from textual.app import App, ComposeResult
    from textual.containers import Container, Grid, Vertical, Horizontal
    from textual.widgets import (
        Button, Checkbox, DataTable, Footer, Header, Input, 
        Label, ListItem, ListView, Markdown, OptionList, 
        ProgressBar, RadioButton, RadioSet, RichLog, 
        Select, Static, Tab, TabbedContent, Tabs, Switch
    )
    from textual.screen import Screen, ModalScreen
    from textual.events import Key
    from textual.reactive import reactive
    from textual import work, on
    TEXTUAL_AVAILABLE = True
except ImportError:
    TEXTUAL_AVAILABLE = False
    print("错误: 需要安装textual库")
    print("安装命令: pip install textual")
    sys.exit(1)


@dataclass
class Module:
    """模块信息"""
    id: str
    name: str
    description: str
    file: str
    address: str
    required: bool
    dependencies: List[str]
    github: Optional[Dict] = None
    category: Optional[str] = None
    icon: Optional[str] = None


@dataclass
class Category:
    """模块分类"""
    name: str
    description: str
    icon: str
    modules: List[Module]


@dataclass
class DeviceConfig:
    """设备配置"""
    name: str
    flash_size: str
    port: str
    baud_rate: int
    default_modules: List[str]


@dataclass
class FlashConfig:
    """烧录配置"""
    modules: Dict[str, Module] = field(default_factory=dict)
    selected_modules: Set[str] = field(default_factory=set)
    dependencies_resolved: bool = False
    missing_dependencies: Set[str] = field(default_factory=set)
    download_queue: List[Tuple[str, str]] = field(default_factory=list)
    downloaded_files: Dict[str, str] = field(default_factory=dict)
    flash_addresses: Dict[str, str] = field(default_factory=dict)


class ModuleSelector(Screen):
    """模块选择界面"""
    CSS = """
    Screen {
        layout: grid;
        grid-size: 1;
        grid-columns: 1fr;
        grid-rows: 1fr 3;
    }
    
    .category-tabs {
        height: 100%;
        width: 100%;
    }
    
    .module-list {
        height: 100%;
        width: 100%;
        border: solid $primary;
    }
    
    .module-item {
        height: auto;
        padding: 1 2;
        border-bottom: solid $surface;
    }
    
    .module-item:hover {
        background: $boost;
    }
    
    .module-item.selected {
        background: $primary;
        color: $text;
    }
    
    .module-checkbox {
        width: 3;
    }
    
    .module-info {
        width: 1fr;
        padding-left: 1;
    }
    
    .module-name {
        font-weight: bold;
        color: $text;
    }
    
    .module-description {
        color: $text-muted;
        size: 0.8;
    }
    
    .action-buttons {
        height: 100%;
        padding: 1 2;
        background: $surface;
    }
    
    .action-buttons Horizontal {
        height: 100%;
        align: center middle;
    }
    
    Button {
        width: 20;
        margin: 0 1;
    }
    """
    
    def __init__(self, config: FlashConfig, categories: List[Category]):
        super().__init__()
        self.config = config
        self.categories = categories
        self.current_category: Optional[Category] = None
        self.selected_modules: Set[str] = set(config.selected_modules)
        
    def compose(self) -> ComposeResult:
        # 创建分类Tab
        with TabbedContent(id="category-tabs", classes="category-tabs"):
            for category in self.categories:
                with Tab(category.name, id=f"tab-{category.name}"):
                    yield Vertical(id=f"category-{category.name}")
        
        # 操作按钮
        with Horizontal(classes="action-buttons"):
            yield Button("全选", id="select-all", variant="primary")
            yield Button("反选", id="invert-selection", variant="primary")
            yield Button("清空", id="clear-selection", variant="warning")
            yield Button("提交", id="submit", variant="success")
            yield Button("返回", id="back", variant="error")
    
    def on_mount(self) -> None:
        # 加载默认模块
        for module_id in self.config.default_modules:
            self.selected_modules.add(module_id)
        
        # 为每个分类创建模块列表
        for category in self.categories:
            container = self.query_one(f"#{category.name}", Vertical)
            for module in category.modules:
                checkbox = Checkbox(
                    label=f"[{module.icon if module.icon else '•'}] {module.name}",
                    id=f"checkbox-{module.id}",
                    value=module.id in self.selected_modules,
                    disabled=module.required
                )
                desc_label = Label(module.description, classes="module-description")
                container.mount(Horizontal(checkbox, desc_label, classes="module-item"))
    
    def on_checkbox_changed(self, event: Checkbox.Changed) -> None:
        module_id = event.checkbox.id.replace("checkbox-", "")
        if event.value:
            self.selected_modules.add(module_id)
        else:
            self.selected_modules.discard(module_id)
    
    def on_button_pressed(self, event: Button.Pressed) -> None:
        if event.button.id == "select-all":
            self._select_all()
        elif event.button.id == "invert-selection":
            self._invert_selection()
        elif event.button.id == "clear-selection":
            self._clear_selection()
        elif event.button.id == "submit":
            self._submit()
        elif event.button.id == "back":
            self.app.pop_screen()
    
    def _select_all(self) -> None:
        for category in self.categories:
            for module in category.modules:
                if not module.required:
                    self.selected_modules.add(module.id)
        self._update_checkboxes()
    
    def _invert_selection(self) -> None:
        all_optional = set()
        for category in self.categories:
            for module in category.modules:
                if not module.required:
                    all_optional.add(module.id)
        
        self.selected_modules = all_optional - self.selected_modules
        self._update_checkboxes()
    
    def _clear_selection(self) -> None:
        # 保留必须模块
        required_modules = set()
        for category in self.categories:
            for module in category.modules:
                if module.required:
                    required_modules.add(module.id)
        
        self.selected_modules = required_modules
        self._update_checkboxes()
    
    def _update_checkboxes(self) -> None:
        for category in self.categories:
            for module in category.modules:
                checkbox = self.query_one(f"#checkbox-{module.id}", Checkbox)
                checkbox.value = module.id in self.selected_modules
    
    def _submit(self) -> None:
        self.config.selected_modules = self.selected_modules
        self.app.switch_screen(DependencyResolver(self.config, self.categories))


class DependencyResolver(Screen):
    """依赖解析界面"""
    CSS = """
    Screen {
        layout: vertical;
    }
    
    .content {
        height: 1fr;
        padding: 2;
    }
    
    .dependency-list {
        height: 1fr;
        border: solid $primary;
        overflow-y: auto;
    }
    
    .dependency-item {
        padding: 1 0;
        border-bottom: solid $surface;
    }
    
    .dependency-item.added {
        color: $success;
    }
    
    .dependency-item.missing {
        color: $error;
    }
    
    .action-buttons {
        padding: 1 2;
        background: $surface;
    }
    """
    
    def __init__(self, config: FlashConfig, categories: List[Category]):
        super().__init__()
        self.config = config
        self.categories = categories
        self.module_map: Dict[str, Module] = {}
        self._build_module_map()
        
    def _build_module_map(self) -> None:
        for category in self.categories:
            for module in category.modules:
                self.module_map[module.id] = module
    
    def compose(self) -> ComposeResult:
        yield Label("依赖解析", id="title", classes="title")
        yield Label("正在检查选中模块的依赖关系...", id="status")
        yield Vertical(id="dependency-list", classes="dependency-list")
        with Horizontal(classes="action-buttons"):
            yield Button("自动补全", id="auto-fix", variant="primary")
            yield Button("手动选择", id="manual-select", variant="primary")
            yield Button("继续", id="continue", variant="success")
            yield Button("返回", id="back", variant="error")
    
    def on_mount(self) -> None:
        self._resolve_dependencies()
    
    def _resolve_dependencies(self) -> None:
        """解析依赖关系"""
        selected = self.config.selected_modules.copy()
        all_dependencies = set()
        missing = set()
        
        # 收集所有依赖
        for module_id in selected:
            module = self.module_map.get(module_id)
            if module:
                for dep_id in module.dependencies:
                    if dep_id not in selected:
                        all_dependencies.add(dep_id)
        
        # 检查哪些依赖缺失
        for dep_id in all_dependencies:
            if dep_id not in selected:
                missing.add(dep_id)
        
        self.config.missing_dependencies = missing
        self.config.dependencies_resolved = len(missing) == 0
        
        # 显示依赖信息
        dep_list = self.query_one("#dependency-list", Vertical)
        dep_list.remove_children()
        
        if len(missing) == 0:
            dep_list.mount(Label("✓ 所有依赖都已满足", classes="dependency-item"))
        else:
            dep_list.mount(Label(f"⚠ 发现 {len(missing)} 个缺失的依赖:", classes="dependency-item"))
            for dep_id in sorted(missing):
                module = self.module_map.get(dep_id)
                if module:
                    dep_list.mount(
                        Horizontal(
                            Label(f"• {module.icon if module.icon else '•'} {module.name}", classes="dependency-item missing"),
                            Label(f"({module.description})", classes="dependency-item missing")
                        )
                    )
    
    def on_button_pressed(self, event: Button.Pressed) -> None:
        if event.button.id == "auto-fix":
            self._auto_fix_dependencies()
        elif event.button.id == "manual-select":
            self.app.switch_screen(ModuleSelector(self.config, self.categories))
        elif event.button.id == "continue":
            if self.config.dependencies_resolved:
                self.app.switch_screen(DownloadScreen(self.config, self.categories))
            else:
                self.query_one("#status", Label).update("请先解决依赖问题!")
        elif event.button.id == "back":
            self.app.switch_screen(ModuleSelector(self.config, self.categories))
    
    def _auto_fix_dependencies(self) -> None:
        """自动添加缺失的依赖"""
        for dep_id in self.config.missing_dependencies:
            self.config.selected_modules.add(dep_id)
        
        # 递归解析新添加的依赖
        self._resolve_dependencies()
        
        # 更新状态
        if self.config.dependencies_resolved:
            self.query_one("#status", Label).update("✓ 所有依赖都已自动添加")
            dep_list = self.query_one("#dependency-list", Vertical)
            dep_list.remove_children()
            dep_list.mount(Label("✓ 所有依赖都已满足", classes="dependency-item added"))
            for dep_id in sorted(self.config.missing_dependencies):
                module = self.module_map.get(dep_id)
                if module:
                    dep_list.mount(
                        Horizontal(
                            Label(f"✓ {module.icon if module.icon else '•'} {module.name}", classes="dependency-item added"),
                            Label(f"({module.description})", classes="dependency-item added")
                        )
                    )
            self.config.missing_dependencies = set()


class DownloadScreen(Screen):
    """文件下载界面"""
    CSS = """
    Screen {
        layout: vertical;
    }
    
    .content {
        height: 1fr;
        padding: 2;
    }
    
    .download-list {
        height: 1fr;
        border: solid $primary;
        overflow-y: auto;
    }
    
    .download-item {
        padding: 1 0;
        border-bottom: solid $surface;
    }
    
    .download-item.completed {
        color: $success;
    }
    
    .download-item.failed {
        color: $error;
    }
    
    .progress-container {
        padding: 1 0;
    }
    
    .action-buttons {
        padding: 1 2;
        background: $surface;
    }
    """
    
    def __init__(self, config: FlashConfig, categories: List[Category]):
        super().__init__()
        self.config = config
        self.categories = categories
        self.module_map: Dict[str, Module] = {}
        self.download_queue: List[Tuple[str, Module]] = []
        self.downloaded_count = 0
        self.total_count = 0
        self._build_module_map()
        
    def _build_module_map(self) -> None:
        for category in self.categories:
            for module in category.modules:
                self.module_map[module.id] = module
    
    def compose(self) -> ComposeResult:
        yield Label("文件下载", id="title", classes="title")
        yield Label("准备从GitHub下载选中模块的文件...", id="status")
        yield ProgressBar(id="progress", total=100, progress=0)
        yield Vertical(id="download-list", classes="download-list")
        with Horizontal(classes="action-buttons"):
            yield Button("开始下载", id="start-download", variant="primary")
            yield Button("跳过下载", id="skip-download", variant="warning")
            yield Button("返回", id="back", variant="error")
    
    def on_mount(self) -> None:
        self._prepare_download_queue()
    
    def _prepare_download_queue(self) -> None:
        """准备下载队列"""
        self.download_queue = []
        for module_id in sorted(self.config.selected_modules):
            module = self.module_map.get(module_id)
            if module and module.github:
                self.download_queue.append((module_id, module))
        
        self.total_count = len(self.download_queue)
        
        # 显示下载列表
        download_list = self.query_one("#download-list", Vertical)
        download_list.remove_children()
        
        if self.total_count == 0:
            download_list.mount(Label("没有需要下载的文件"))
        else:
            for module_id, module in self.download_queue:
                download_list.mount(
                    Horizontal(
                        Label(f"{module.icon if module.icon else '•'} {module.name}", classes="download-item"),
                        Label(f"→ {module.file}", classes="download-item")
                    )
                )
    
    @work(thread=True)
    def _download_file(self, module_id: str, module: Module, output_dir: str = "downloaded") -> bool:
        """下载单个文件"""
        try:
            # 创建输出目录
            os.makedirs(output_dir, exist_ok=True)
            
            # 构建下载URL
            github = module.github
            url = f"{github['base_url'] if 'base_url' in github else 'https://raw.githubusercontent.com'}/" \
                  f"{github['repo']}/{github['branch']}/{github['path']}"
            
            # 下载文件
            response = requests.get(url, timeout=30)
            response.raise_for_status()
            
            # 保存文件
            output_path = os.path.join(output_dir, module.file)
            os.makedirs(os.path.dirname(output_path), exist_ok=True)
            
            with open(output_path, 'wb') as f:
                f.write(response.content)
            
            # 记录下载信息
            self.config.downloaded_files[module_id] = output_path
            self.config.flash_addresses[module_id] = module.address
            
            return True
            
        except Exception as e:
            print(f"下载失败 {module.name}: {e}")
            return False
    
    @work(thread=True)
    async def _download_all(self) -> None:
        """下载所有文件"""
        if self.total_count == 0:
            self.query_one("#status", Label).update("没有需要下载的文件")
            return
        
        self.query_one("#status", Label).update(f"正在下载 {self.total_count} 个文件...")
        self.query_one("#progress", ProgressBar).total = self.total_count
        self.query_one("#progress", ProgressBar).progress = 0
        
        output_dir = "downloaded"
        success_count = 0
        
        for module_id, module in self.download_queue:
            # 更新状态
            self.call_after_refresh(
                lambda mid=module_id, m=module: self._update_download_status(mid, m, "downloading")
            )
            
            # 下载文件
            success = self._download_file(module_id, module, output_dir)
            
            if success:
                success_count += 1
                self.call_after_refresh(
                    lambda mid=module_id, m=module: self._update_download_status(mid, m, "completed")
                )
            else:
                self.call_after_refresh(
                    lambda mid=module_id, m=module: self._update_download_status(mid, m, "failed")
                )
            
            # 更新进度
            self.downloaded_count += 1
            self.call_after_refresh(
                lambda: self.query_one("#progress", ProgressBar).update(progress=self.downloaded_count)
            )
        
        # 下载完成
        self.call_after_refresh(
            lambda: self.query_one("#status", Label).update(
                f"下载完成: {success_count}/{self.total_count} 个文件"
            )
        )
    
    def _update_download_status(self, module_id: str, module: Module, status: str) -> None:
        """更新下载状态显示"""
        download_list = self.query_one("#download-list", Vertical)
        for child in download_list.children:
            if isinstance(child, Horizontal) and len(child.children) >= 2:
                name_label = child.children[0]
                if module.name in name_label.renderable:
                    # 更新状态
                    if status == "completed":
                        name_label.styles.color = "$success"
                        child.add_class("completed")
                    elif status == "failed":
                        name_label.styles.color = "$error"
                        child.add_class("failed")
                    elif status == "downloading":
                        name_label.styles.color = "$primary"
    
    def on_button_pressed(self, event: Button.Pressed) -> None:
        if event.button.id == "start-download":
            self._download_all()
        elif event.button.id == "skip-download":
            # 直接进入确认界面
            self.app.switch_screen(ConfirmationScreen(self.config, self.categories))
        elif event.button.id == "back":
            self.app.switch_screen(DependencyResolver(self.config, self.categories))


class ConfirmationScreen(Screen):
    """确认界面"""
    CSS = """
    Screen {
        layout: vertical;
    }
    
    .content {
        height: 1fr;
        padding: 2;
    }
    
    .report {
        height: 1fr;
        border: solid $primary;
        overflow-y: auto;
        padding: 1;
    }
    
    .report-section {
        padding: 1 0;
        border-bottom: solid $surface;
    }
    
    .report-section-title {
        font-weight: bold;
        color: $primary;
    }
    
    .module-entry {
        padding: 0.5 0;
    }
    
    .action-buttons {
        padding: 1 2;
        background: $surface;
    }
    """
    
    def __init__(self, config: FlashConfig, categories: List[Category]):
        super().__init__()
        self.config = config
        self.categories = categories
        self.module_map: Dict[str, Module] = {}
        self._build_module_map()
        
    def _build_module_map(self) -> None:
        for category in self.categories:
            for module in category.modules:
                self.module_map[module.id] = module
    
    def compose(self) -> ComposeResult:
        yield Label("烧录确认", id="title", classes="title")
        yield Label("请确认烧录配置", id="status")
        yield Vertical(id="report", classes="report")
        with Horizontal(classes="action-buttons"):
            yield Button("确认并烧录", id="confirm-flash", variant="success")
            yield Button("保存配置", id="save-config", variant="primary")
            yield Button("返回", id="back", variant="error")
    
    def on_mount(self) -> None:
        self._generate_report()
    
    def _generate_report(self) -> None:
        """生成烧录报告"""
        report = self.query_one("#report", Vertical)
        report.remove_children()
        
        # 设备信息
        report.mount(Label("设备配置", classes="report-section-title"))
        report.mount(Label(f"设备: ESP32-S3-Touch-AMOLED-1.8"))
        report.mount(Label(f"Flash大小: 8MB"))
        report.mount(Label(f"串口: /dev/ttyUSB0"))
        report.mount(Label(f"波特率: 115200"))
        
        report.mount(Label(""))
        
        # 选中模块
        report.mount(Label("选中模块", classes="report-section-title"))
        
        # 按分类分组显示
        category_modules: Dict[str, List[Module]] = {}
        for category in self.categories:
            category_modules[category.name] = []
        
        for module_id in sorted(self.config.selected_modules):
            module = self.module_map.get(module_id)
            if module:
                category_modules[module.category or "其他"].append(module)
        
        for category_name, modules in category_modules.items():
            if modules:
                report.mount(Label(f"  {category_name}:", classes="report-section-title"))
                for module in modules:
                    file_path = self.config.downloaded_files.get(module.id, module.file)
                    address = self.config.flash_addresses.get(module.id, module.address)
                    report.mount(
                        Label(f"    • {module.name} ({module.description}) → {file_path} @ {address}", 
                              classes="module-entry")
                    )
        
        report.mount(Label(""))
        
        # 依赖关系
        report.mount(Label("依赖关系", classes="report-section-title"))
        if self.config.dependencies_resolved:
            report.mount(Label("✓ 所有依赖都已满足"))
        else:
            report.mount(Label("⚠ 有缺失的依赖:"))
            for dep_id in self.config.missing_dependencies:
                module = self.module_map.get(dep_id)
                if module:
                    report.mount(Label(f"    - {module.name}"))
        
        report.mount(Label(""))
        
        # 下载状态
        report.mount(Label("下载状态", classes="report-section-title"))
        if len(self.config.downloaded_files) > 0:
            report.mount(Label(f"✓ 已下载 {len(self.config.downloaded_files)} 个文件"))
        else:
            report.mount(Label("⚠ 未下载任何文件"))
    
    def on_button_pressed(self, event: Button.Pressed) -> None:
        if event.button.id == "confirm-flash":
            self.app.switch_screen(FlashScreen(self.config, self.categories))
        elif event.button.id == "save-config":
            self._save_config()
        elif event.button.id == "back":
            self.app.switch_screen(DownloadScreen(self.config, self.categories))
    
    def _save_config(self) -> None:
        """保存配置到文件"""
        config_data = {
            "selected_modules": list(self.config.selected_modules),
            "downloaded_files": self.config.downloaded_files,
            "flash_addresses": self.config.flash_addresses,
            "dependencies_resolved": self.config.dependencies_resolved,
            "timestamp": time.strftime("%Y-%m-%d %H:%M:%S")
        }
        
        with open("flash_config.json", "w", encoding="utf-8") as f:
            json.dump(config_data, f, indent=2, ensure_ascii=False)
        
        self.query_one("#status", Label).update("配置已保存到 flash_config.json")


class FlashScreen(Screen):
    """烧录界面"""
    CSS = """
    Screen {
        layout: vertical;
    }
    
    .content {
        height: 1fr;
        padding: 2;
    }
    
    .flash-log {
        height: 1fr;
        border: solid $primary;
        overflow-y: auto;
        padding: 1;
    }
    
    .action-buttons {
        padding: 1 2;
        background: $surface;
    }
    """
    
    def __init__(self, config: FlashConfig, categories: List[Category]):
        super().__init__()
        self.config = config
        self.categories = categories
        self.module_map: Dict[str, Module] = {}
        self._build_module_map()
        
    def _build_module_map(self) -> None:
        for category in self.categories:
            for module in category.modules:
                self.module_map[module.id] = module
    
    def compose(self) -> ComposeResult:
        yield Label("固件烧录", id="title", classes="title")
        yield Label("准备烧录固件到设备...", id="status")
        yield RichLog(id="flash-log", classes="flash-log")
        with Horizontal(classes="action-buttons"):
            yield Button("开始烧录", id="start-flash", variant="success")
            yield Button("检查设备", id="check-device", variant="primary")
            yield Button("返回", id="back", variant="error")
    
    def on_mount(self) -> None:
        self._log_message("ESP32-S3 固件烧录工具")
        self._log_message(f"选中模块: {len(self.config.selected_modules)} 个")
        self._log_message(f"下载文件: {len(self.config.downloaded_files)} 个")
    
    def _log_message(self, message: str) -> None:
        """记录日志消息"""
        log = self.query_one("#flash-log", RichLog)
        log.write_line(message)
    
    def _check_device(self) -> bool:
        """检查设备是否连接"""
        try:
            # 尝试检查串口
            import serial
            try:
                port = "/dev/ttyUSB0"
                ser = serial.Serial(port, baudrate=115200, timeout=1)
                ser.close()
                self._log_message(f"✓ 设备在 {port} 连接正常")
                return True
            except serial.SerialException as e:
                self._log_message(f"⚠ 串口检查失败: {e}")
                return False
        except ImportError:
            self._log_message("⚠ pyserial库未安装，无法检查设备")
            return False
    
    def _flash_firmware(self) -> bool:
        """执行烧录操作"""
        self._log_message("开始烧录固件...")
        
        # 检查esptool.py
        try:
            result = subprocess.run(
                ["esptool.py", "--version"],
                capture_output=True,
                text=True,
                timeout=5
            )
            if result.returncode == 0:
                self._log_message(f"✓ esptool.py 版本: {result.stdout.strip()}")
            else:
                self._log_message("✗ esptool.py 未找到")
                return False
        except Exception as e:
            self._log_message(f"✗ esptool.py 检查失败: {e}")
            return False
        
        # 准备烧录命令
        port = "/dev/ttyUSB0"
        baud_rate = 115200
        
        # 烧录每个模块
        for module_id in sorted(self.config.selected_modules, 
                                key=lambda x: int(self.module_map[x].address, 16)):
            module = self.module_map[module_id]
            file_path = self.config.downloaded_files.get(module_id)
            
            if not file_path or not os.path.exists(file_path):
                self._log_message(f"✗ 文件不存在: {module.file}")
                continue
            
            self._log_message(f"烧录模块: {module.name} ({module.file}) @ {module.address}")
            
            try:
                cmd = [
                    "esptool.py",
                    "--port", port,
                    "--baud", str(baud_rate),
                    "write_flash",
                    module.address,
                    file_path
                ]
                
                self._log_message(f"执行命令: {' '.join(cmd)}")
                
                result = subprocess.run(
                    cmd,
                    capture_output=True,
                    text=True,
                    timeout=30
                )
                
                if result.returncode == 0:
                    self._log_message(f"✓ 成功烧录 {module.name}")
                else:
                    self._log_message(f"✗ 烧录失败 {module.name}: {result.stderr}")
                    return False
                    
            except subprocess.TimeoutExpired:
                self._log_message(f"✗ 烧录超时 {module.name}")
                return False
            except Exception as e:
                self._log_message(f"✗ 烧录错误 {module.name}: {e}")
                return False
        
        self._log_message("✓ 所有模块烧录完成!")
        return True
    
    def on_button_pressed(self, event: Button.Pressed) -> None:
        if event.button.id == "start-flash":
            if self._check_device():
                if self._flash_firmware():
                    self.query_one("#status", Label).update("烧录完成!")
                else:
                    self.query_one("#status", Label).update("烧录失败!")
        elif event.button.id == "check-device":
            if self._check_device():
                self.query_one("#status", Label).update("设备检查通过")
            else:
                self.query_one("#status", Label).update("设备检查失败")
        elif event.button.id == "back":
            self.app.switch_screen(ConfirmationScreen(self.config, self.categories))


class MainScreen(Screen):
    """主界面"""
    CSS = """
    Screen {
        layout: vertical;
        align: center middle;
    }
    
    .title {
        font-size: 2;
        font-weight: bold;
        color: $primary;
        padding: 2;
    }
    
    .subtitle {
        color: $text-muted;
        padding: 1 2;
    }
    
    .menu {
        padding: 2;
    }
    
    .menu Button {
        width: 30;
        margin: 1 0;
    }
    
    .footer {
        padding: 1 2;
        color: $text-muted;
    }
    """
    
    def __init__(self, config: FlashConfig, categories: List[Category]):
        super().__init__()
        self.config = config
        self.categories = categories
    
    def compose(self) -> ComposeResult:
        yield Label("ESP32-S3 Touch AMOLED 1.8", classes="title")
        yield Label("固件烧录工具", classes="title")
        yield Label("请选择操作", classes="subtitle")
        
        with Vertical(classes="menu"):
            yield Button("选择模块", id="select-modules", variant="primary")
            yield Button("加载配置", id="load-config", variant="primary")
            yield Button("快速烧录", id="quick-flash", variant="success")
            yield Button("退出", id="exit", variant="error")
        
        yield Label("使用箭头键导航，Enter选择，Esc返回", classes="footer")
    
    def on_button_pressed(self, event: Button.Pressed) -> None:
        if event.button.id == "select-modules":
            self.app.switch_screen(ModuleSelector(self.config, self.categories))
        elif event.button.id == "load-config":
            self._load_config()
        elif event.button.id == "quick-flash":
            # 快速烧录：使用默认配置
            self.config.selected_modules = set(self.config.default_modules)
            self.app.switch_screen(DependencyResolver(self.config, self.categories))
        elif event.button.id == "exit":
            self.app.exit()
    
    def _load_config(self) -> None:
        """加载配置文件"""
        try:
            with open("flash_config.json", "r", encoding="utf-8") as f:
                config_data = json.load(f)
            
            self.config.selected_modules = set(config_data.get("selected_modules", []))
            self.config.downloaded_files = config_data.get("downloaded_files", {})
            self.config.flash_addresses = config_data.get("flash_addresses", {})
            self.config.dependencies_resolved = config_data.get("dependencies_resolved", False)
            
            self.query_one("#status", Label).update("配置加载成功")
            self.app.switch_screen(ConfirmationScreen(self.config, self.categories))
        except FileNotFoundError:
            self.query_one("#status", Label).update("配置文件不存在")
        except Exception as e:
            self.query_one("#status", Label).update(f"加载失败: {e}")


class FlashToolApp(App):
    """主应用"""
    CSS = """
    App {
        background: $background;
        color: $text;
    }
    
    Screen {
        layout: grid;
        grid-size: 1;
    }
    """
    
    BINDINGS = [
        ("escape", "pop_screen", "返回"),
        ("q", "quit", "退出"),
    ]
    
    def __init__(self, modules_file: str = "modules.json"):
        super().__init__()
        self.modules_file = modules_file
        self.config: Optional[FlashConfig] = None
        self.categories: List[Category] = []
        self.device_config: Optional[DeviceConfig] = None
    
    def on_ready(self) -> None:
        self._load_configuration()
    
    def _load_configuration(self) -> None:
        """加载配置文件"""
        try:
            with open(self.modules_file, "r", encoding="utf-8") as f:
                data = json.load(f)
            
            # 解析分类
            self.categories = []
            for cat_data in data.get("categories", []):
                modules = []
                for mod_data in cat_data.get("modules", []):
                    module = Module(
                        id=mod_data["id"],
                        name=mod_data["name"],
                        description=mod_data["description"],
                        file=mod_data["file"],
                        address=mod_data["address"],
                        required=mod_data.get("required", False),
                        dependencies=mod_data.get("dependencies", []),
                        github=mod_data.get("github"),
                        category=cat_data["name"],
                        icon=cat_data.get("icon", "•")
                    )
                    modules.append(module)
                
                category = Category(
                    name=cat_data["name"],
                    description=cat_data["description"],
                    icon=cat_data.get("icon", "•"),
                    modules=modules
                )
                self.categories.append(category)
            
            # 解析设备配置
            device_data = data.get("device", {})
            self.device_config = DeviceConfig(
                name=device_data.get("name", "ESP32-S3"),
                flash_size=device_data.get("flash_size", "8MB"),
                port=device_data.get("port", "/dev/ttyUSB0"),
                baud_rate=device_data.get("baud_rate", 115200),
                default_modules=device_data.get("default_modules", [])
            )
            
            # 初始化Flash配置
            self.config = FlashConfig(
                default_modules=self.device_config.default_modules
            )
            
            # 显示主界面
            self.switch_screen(MainScreen(self.config, self.categories))
            
        except FileNotFoundError:
            self.mount(Label(f"错误: 配置文件 {self.modules_file} 不存在"))
        except json.JSONDecodeError as e:
            self.mount(Label(f"错误: 配置文件格式无效: {e}"))
        except Exception as e:
            self.mount(Label(f"错误: 加载配置失败: {e}"))
    
    def on_key(self, event: Key) -> None:
        if event.key == "q":
            self.exit()


def main():
    """主函数"""
    import argparse
    
    parser = argparse.ArgumentParser(description="ESP32-S3 Touch AMOLED 1.8 固件烧录工具")
    parser.add_argument("--modules", "-m", default="modules.json", 
                        help="模块配置文件路径")
    parser.add_argument("--port", "-p", default="/dev/ttyUSB0",
                        help="串口设备路径")
    parser.add_argument("--baud", "-b", type=int, default=115200,
                        help="波特率")
    
    args = parser.parse_args()
    
    # 设置设备配置
    os.environ["ESPTOOL_PORT"] = args.port
    os.environ["ESPTOOL_BAUD"] = str(args.baud)
    
    # 运行应用
    app = FlashToolApp(modules_file=args.modules)
    app.run()


if __name__ == "__main__":
    main()
