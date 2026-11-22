#!/usr/bin/env python3
"""
ESP32-S3 Touch AMOLED 1.8 模块烧录工具 - 简化版
使用curses实现TUI界面，不需要额外依赖
"""

import json
import os
import sys
import time
import subprocess
import requests
import curses
from pathlib import Path
from typing import Dict, List, Set, Optional, Tuple
from dataclasses import dataclass, field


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


class FlashToolSimple:
    """简化版烧录工具"""
    
    def __init__(self, modules_file: str = "modules.json"):
        self.modules_file = modules_file
        self.config: FlashConfig = FlashConfig()
        self.categories: List[Category] = []
        self.module_map: Dict[str, Module] = {}
        self.device_config: Optional[DeviceConfig] = None
        self.current_category_index = 0
        self.current_module_index = 0
        self.stdscr = None
        
    def load_configuration(self) -> bool:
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
                    self.module_map[module.id] = module
                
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
            
            # 初始化选中模块
            self.config.selected_modules = set(self.device_config.default_modules)
            
            return True
            
        except FileNotFoundError:
            print(f"错误: 配置文件 {self.modules_file} 不存在")
            return False
        except json.JSONDecodeError as e:
            print(f"错误: 配置文件格式无效: {e}")
            return False
        except Exception as e:
            print(f"错误: 加载配置失败: {e}")
            return False
    
    def resolve_dependencies(self) -> Set[str]:
        """解析依赖关系"""
        selected = self.config.selected_modules.copy()
        missing = set()
        
        # 收集所有依赖
        for module_id in selected:
            module = self.module_map.get(module_id)
            if module:
                for dep_id in module.dependencies:
                    if dep_id not in selected:
                        missing.add(dep_id)
        
        return missing
    
    def auto_fix_dependencies(self) -> Set[str]:
        """自动添加缺失的依赖"""
        changed = True
        while changed:
            changed = False
            missing = self.resolve_dependencies()
            
            if missing:
                for dep_id in missing:
                    self.config.selected_modules.add(dep_id)
                    changed = True
        
        return self.resolve_dependencies()
    
    def download_file(self, module_id: str, module: Module, output_dir: str = "downloaded") -> bool:
        """下载单个文件"""
        try:
            # 创建输出目录
            os.makedirs(output_dir, exist_ok=True)
            
            if not module.github:
                print(f"  模块 {module.name} 没有GitHub配置")
                return False
                
            # 构建下载URL
            github = module.github
            base_url = github.get('base_url', 'https://raw.githubusercontent.com')
            url = f"{base_url}/{github['repo']}/{github['branch']}/{github['path']}"
            
            # 下载文件
            print(f"  下载: {module.name} ({module.file})...")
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
            
            print(f"  ✓ 成功下载 {module.name}")
            return True
            
        except Exception as e:
            print(f"  ✗ 下载失败 {module.name}: {e}")
            return False
    
    def download_all(self) -> bool:
        """下载所有选中模块的文件"""
        print("\n开始下载文件...")
        
        success_count = 0
        total_count = 0
        
        for module_id in sorted(self.config.selected_modules):
            module = self.module_map.get(module_id)
            if module and module.github:
                total_count += 1
        
        if total_count == 0:
            print("没有需要下载的文件")
            return True
        
        for module_id in sorted(self.config.selected_modules):
            module = self.module_map.get(module_id)
            if module and module.github:
                if self.download_file(module_id, module):
                    success_count += 1
        
        print(f"\n下载完成: {success_count}/{total_count} 个文件")
        return success_count == total_count
    
    def check_device(self) -> bool:
        """检查设备是否连接"""
        try:
            import serial
            port = self.device_config.port if self.device_config else "/dev/ttyUSB0"
            ser = serial.Serial(port, baudrate=115200, timeout=1)
            ser.close()
            print(f"✓ 设备在 {port} 连接正常")
            return True
        except ImportError:
            print("⚠ pyserial库未安装，无法检查设备")
            print("安装命令: pip install pyserial")
            return False
        except Exception as e:
            print(f"⚠ 设备检查失败: {e}")
            return False
    
    def flash_firmware(self) -> bool:
        """执行烧录操作"""
        print("\n开始烧录固件...")
        
        # 检查esptool.py
        try:
            result = subprocess.run(
                ["esptool.py", "--version"],
                capture_output=True,
                text=True,
                timeout=5
            )
            if result.returncode == 0:
                print(f"✓ esptool.py 版本: {result.stdout.strip()}")
            else:
                print("✗ esptool.py 未找到")
                print("安装命令: pip install esptool")
                return False
        except Exception as e:
            print(f"✗ esptool.py 检查失败: {e}")
            return False
        
        port = self.device_config.port if self.device_config else "/dev/ttyUSB0"
        baud_rate = self.device_config.baud_rate if self.device_config else 115200
        
        # 烧录每个模块
        for module_id in sorted(self.config.selected_modules, 
                                key=lambda x: int(self.module_map[x].address, 16)):
            module = self.module_map[module_id]
            file_path = self.config.downloaded_files.get(module_id)
            
            if not file_path or not os.path.exists(file_path):
                print(f"✗ 文件不存在: {module.file}")
                continue
            
            print(f"烧录模块: {module.name} ({module.file}) @ {module.address}")
            
            try:
                cmd = [
                    "esptool.py",
                    "--port", port,
                    "--baud", str(baud_rate),
                    "write_flash",
                    module.address,
                    file_path
                ]
                
                print(f"  命令: {' '.join(cmd)}")
                
                result = subprocess.run(
                    cmd,
                    capture_output=True,
                    text=True,
                    timeout=30
                )
                
                if result.returncode == 0:
                    print(f"  ✓ 成功烧录 {module.name}")
                else:
                    print(f"  ✗ 烧录失败 {module.name}: {result.stderr}")
                    return False
                    
            except subprocess.TimeoutExpired:
                print(f"  ✗ 烧录超时 {module.name}")
                return False
            except Exception as e:
                print(f"  ✗ 烧录错误 {module.name}: {e}")
                return False
        
        print("\n✓ 所有模块烧录完成!")
        return True
    
    def generate_report(self) -> str:
        """生成烧录报告"""
        report = []
        report.append("=" * 60)
        report.append("ESP32-S3 Touch AMOLED 1.8 烧录报告")
        report.append("=" * 60)
        report.append("")
        
        # 设备信息
        report.append("设备配置:")
        if self.device_config:
            report.append(f"  设备: {self.device_config.name}")
            report.append(f"  Flash大小: {self.device_config.flash_size}")
            report.append(f"  串口: {self.device_config.port}")
            report.append(f"  波特率: {self.device_config.baud_rate}")
        report.append("")
        
        # 选中模块
        report.append("选中模块:")
        category_modules: Dict[str, List[Module]] = {}
        for category in self.categories:
            category_modules[category.name] = []
        
        for module_id in sorted(self.config.selected_modules):
            module = self.module_map.get(module_id)
            if module:
                category_modules[module.category or "其他"].append(module)
        
        for category_name, modules in category_modules.items():
            if modules:
                report.append(f"  {category_name}:")
                for module in modules:
                    file_path = self.config.downloaded_files.get(module.id, module.file)
                    address = self.config.flash_addresses.get(module.id, module.address)
                    report.append(f"    • {module.name} ({module.description})")
                    report.append(f"      文件: {file_path}")
                    report.append(f"      地址: {address}")
        report.append("")
        
        # 依赖关系
        report.append("依赖关系:")
        missing = self.resolve_dependencies()
        if len(missing) == 0:
            report.append("  ✓ 所有依赖都已满足")
        else:
            report.append("  ⚠ 有缺失的依赖:")
            for dep_id in sorted(missing):
                module = self.module_map.get(dep_id)
                if module:
                    report.append(f"    - {module.name}")
        report.append("")
        
        # 下载状态
        report.append("下载状态:")
        if len(self.config.downloaded_files) > 0:
            report.append(f"  ✓ 已下载 {len(self.config.downloaded_files)} 个文件")
        else:
            report.append("  ⚠ 未下载任何文件")
        report.append("")
        
        report.append("=" * 60)
        return "\n".join(report)
    
    def save_config(self, filename: str = "flash_config.json") -> bool:
        """保存配置到文件"""
        try:
            config_data = {
                "selected_modules": list(self.config.selected_modules),
                "downloaded_files": self.config.downloaded_files,
                "flash_addresses": self.config.flash_addresses,
                "dependencies_resolved": self.config.dependencies_resolved,
                "timestamp": time.strftime("%Y-%m-%d %H:%M:%S")
            }
            
            with open(filename, "w", encoding="utf-8") as f:
                json.dump(config_data, f, indent=2, ensure_ascii=False)
            
            print(f"✓ 配置已保存到 {filename}")
            return True
        except Exception as e:
            print(f"✗ 保存配置失败: {e}")
            return False
    
    def load_config(self, filename: str = "flash_config.json") -> bool:
        """加载配置文件"""
        try:
            with open(filename, "r", encoding="utf-8") as f:
                config_data = json.load(f)
            
            self.config.selected_modules = set(config_data.get("selected_modules", []))
            self.config.downloaded_files = config_data.get("downloaded_files", {})
            self.config.flash_addresses = config_data.get("flash_addresses", {})
            self.config.dependencies_resolved = config_data.get("dependencies_resolved", False)
            
            print(f"✓ 配置从 {filename} 加载成功")
            return True
        except FileNotFoundError:
            print(f"⚠ 配置文件 {filename} 不存在")
            return False
        except Exception as e:
            print(f"✗ 加载配置失败: {e}")
            return False
    
    def interactive_module_selection(self):
        """交互式模块选择"""
        print("\n" + "=" * 60)
        print("模块选择界面")
        print("=" * 60)
        print("\n分类:")
        
        for i, category in enumerate(self.categories):
            print(f"  {i+1}. {category.icon} {category.name} - {category.description}")
        
        print(f"\n当前分类: {self.categories[self.current_category_index].name}")
        print("\n模块列表:")
        
        current_category = self.categories[self.current_category_index]
        for i, module in enumerate(current_category.modules):
            status = "✓" if module.id in self.config.selected_modules else "○"
            required = " [必须]" if module.required else ""
            print(f"  {i+1}. {status} {module.icon if module.icon else '•'} {module.name}{required}")
            print(f"     {module.description}")
        
        print("\n操作:")
        print("  [1-9] 选择分类")
        print("  [a-z] 选择/取消选择模块")
        print("  [s] 全选")
        print("  [c] 清空")
        print("  [d] 解析依赖")
        print("  [n] 下一步")
        print("  [q] 返回")
        print("  [h] 帮助")
        
        while True:
            try:
                key = input("\n请输入操作: ").lower().strip()
                
                if key == 'q':
                    return False
                elif key == 'n':
                    return True
                elif key == 's':
                    # 全选
                    for module in current_category.modules:
                        if not module.required:
                            self.config.selected_modules.add(module.id)
                    print("✓ 已全选当前分类的可选模块")
                elif key == 'c':
                    # 清空
                    for module in current_category.modules:
                        if not module.required:
                            self.config.selected_modules.discard(module.id)
                    print("✓ 已清空当前分类的可选模块")
                elif key == 'd':
                    # 解析依赖
                    missing = self.resolve_dependencies()
                    if missing:
                        print(f"\n⚠ 发现 {len(missing)} 个缺失的依赖:")
                        for dep_id in sorted(missing):
                            module = self.module_map.get(dep_id)
                            if module:
                                print(f"  - {module.name}")
                        
                        fix = input("是否自动添加缺失的依赖? (y/n): ").lower()
                        if fix == 'y':
                            self.auto_fix_dependencies()
                            print("✓ 依赖已自动添加")
                    else:
                        print("✓ 所有依赖都已满足")
                elif key == 'h':
                    self.interactive_module_selection()  # 重新显示帮助
                    return False
                elif key.isdigit():
                    # 选择分类
                    cat_index = int(key) - 1
                    if 0 <= cat_index < len(self.categories):
                        self.current_category_index = cat_index
                        self.interactive_module_selection()
                        return False
                elif key.isalpha():
                    # 选择模块
                    mod_index = ord(key) - ord('a')
                    if 0 <= mod_index < len(current_category.modules):
                        module = current_category.modules[mod_index]
                        if module.id in self.config.selected_modules:
                            if not module.required:
                                self.config.selected_modules.discard(module.id)
                                print(f"✓ 已取消选择 {module.name}")
                        else:
                            self.config.selected_modules.add(module.id)
                            print(f"✓ 已选择 {module.name}")
                    else:
                        print("⚠ 无效的模块索引")
                else:
                    print("⚠ 无效的操作")
                    
            except KeyboardInterrupt:
                return False
    
    def interactive_main_menu(self):
        """交互式主菜单"""
        while True:
            print("\n" + "=" * 60)
            print("ESP32-S3 Touch AMOLED 1.8 固件烧录工具")
            print("=" * 60)
            print("\n主菜单:")
            print("  1. 选择模块")
            print("  2. 检查依赖")
            print("  3. 下载文件")
            print("  4. 生成报告")
            print("  5. 保存配置")
            print("  6. 加载配置")
            print("  7. 快速烧录 (使用默认配置)")
            print("  8. 自定义烧录")
            print("  9. 退出")
            
            try:
                choice = input("\n请选择操作 (1-9): ").strip()
                
                if choice == '1':
                    if self.interactive_module_selection():
                        # 解析依赖
                        missing = self.resolve_dependencies()
                        if missing:
                            print(f"\n⚠ 发现 {len(missing)} 个缺失的依赖")
                            fix = input("是否自动添加缺失的依赖? (y/n): ").lower()
                            if fix == 'y':
                                self.auto_fix_dependencies()
                                print("✓ 依赖已自动添加")
                elif choice == '2':
                    missing = self.resolve_dependencies()
                    if missing:
                        print(f"\n⚠ 发现 {len(missing)} 个缺失的依赖:")
                        for dep_id in sorted(missing):
                            module = self.module_map.get(dep_id)
                            if module:
                                print(f"  - {module.name}")
                        
                        fix = input("是否自动添加缺失的依赖? (y/n): ").lower()
                        if fix == 'y':
                            self.auto_fix_dependencies()
                            print("✓ 依赖已自动添加")
                    else:
                        print("✓ 所有依赖都已满足")
                elif choice == '3':
                    if self.download_all():
                        print("✓ 所有文件下载完成")
                elif choice == '4':
                    report = self.generate_report()
                    print(report)
                elif choice == '5':
                    filename = input("输入配置文件名 (默认: flash_config.json): ").strip()
                    if not filename:
                        filename = "flash_config.json"
                    self.save_config(filename)
                elif choice == '6':
                    filename = input("输入配置文件名 (默认: flash_config.json): ").strip()
                    if not filename:
                        filename = "flash_config.json"
                    self.load_config(filename)
                elif choice == '7':
                    # 快速烧录：使用默认配置
                    self.config.selected_modules = set(self.device_config.default_modules if self.device_config else [])
                    missing = self.auto_fix_dependencies()
                    if not missing:
                        if self.download_all():
                            if self.check_device():
                                if self.flash_firmware():
                                    print("✓ 快速烧录完成!")
                elif choice == '8':
                    # 自定义烧录流程
                    if self.interactive_module_selection():
                        missing = self.resolve_dependencies()
                        if missing:
                            print(f"\n⚠ 发现 {len(missing)} 个缺失的依赖")
                            fix = input("是否自动添加缺失的依赖? (y/n): ").lower()
                            if fix == 'y':
                                self.auto_fix_dependencies()
                                print("✓ 依赖已自动添加")
                        
                        # 生成报告
                        report = self.generate_report()
                        print(report)
                        
                        # 确认
                        confirm = input("\n是否继续下载和烧录? (y/n): ").lower()
                        if confirm == 'y':
                            if self.download_all():
                                if self.check_device():
                                    if self.flash_firmware():
                                        print("✓ 自定义烧录完成!")
                elif choice == '9':
                    print("bye!")
                    break
                else:
                    print("⚠ 无效的选择")
                    
            except KeyboardInterrupt:
                print("\nbye!")
                break
    
    def run(self):
        """运行应用"""
        if not self.load_configuration():
            return False
        
        print("✓ 配置加载成功")
        print(f"  分类: {len(self.categories)} 个")
        print(f"  模块: {len(self.module_map)} 个")
        print(f"  默认模块: {len(self.device_config.default_modules if self.device_config else [])} 个")
        
        self.interactive_main_menu()
        return True


def main():
    """主函数"""
    import argparse
    
    parser = argparse.ArgumentParser(description="ESP32-S3 Touch AMOLED 1.8 固件烧录工具 - 简化版")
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
    app = FlashToolSimple(modules_file=args.modules)
    app.run()


if __name__ == "__main__":
    main()
