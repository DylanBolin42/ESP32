#!/usr/bin/env python3
"""
测试脚本，验证烧录工具的基本功能
"""

import sys
import os

# 将当前目录添加到Python路径
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from flash_tool_simple import FlashToolSimple

def test_load_configuration():
    """测试配置加载"""
    print("测试配置加载...")
    tool = FlashToolSimple("modules.json")
    if tool.load_configuration():
        print(f"✓ 配置加载成功")
        print(f"  分类数量: {len(tool.categories)}")
        print(f"  模块数量: {len(tool.module_map)}")
        print(f"  设备配置: {tool.device_config.name if tool.device_config else '无'}")
        return True
    else:
        print("✗ 配置加载失败")
        return False

def test_dependency_resolution():
    """测试依赖解析"""
    print("\n测试依赖解析...")
    tool = FlashToolSimple("modules.json")
    if not tool.load_configuration():
        return False
    
    # 选择一些模块
    tool.config.selected_modules = {"ui_demo", "lvgl"}
    
    # 解析依赖
    missing = tool.resolve_dependencies()
    print(f"  选中模块: {len(tool.config.selected_modules)} 个")
    print(f"  缺失依赖: {len(missing)} 个")
    
    if missing:
        for dep_id in sorted(missing):
            module = tool.module_map.get(dep_id)
            if module:
                print(f"    - {module.name}")
    
    # 自动修复
    tool.auto_fix_dependencies()
    missing_after = tool.resolve_dependencies()
    print(f"  自动修复后缺失依赖: {len(missing_after)} 个")
    
    return len(missing_after) == 0

def test_report_generation():
    """测试报告生成"""
    print("\n测试报告生成...")
    tool = FlashToolSimple("modules.json")
    if not tool.load_configuration():
        return False
    
    # 选择一些模块
    tool.config.selected_modules = {"bootloader", "partition_table", "display_driver", "ui_demo"}
    tool.auto_fix_dependencies()
    
    # 生成报告
    report = tool.generate_report()
    print("  报告生成成功")
    print("  报告预览:")
    lines = report.split('\n')
    for line in lines[:20]:  # 只显示前20行
        print(f"    {line}")
    if len(lines) > 20:
        print(f"    ... (还有 {len(lines) - 20} 行)")
    
    return True

def test_config_save_load():
    """测试配置保存和加载"""
    print("\n测试配置保存和加载...")
    tool = FlashToolSimple("modules.json")
    if not tool.load_configuration():
        return False
    
    # 选择一些模块
    tool.config.selected_modules = {"bootloader", "partition_table", "lvgl"}
    tool.auto_fix_dependencies()
    
    # 保存配置
    if tool.save_config("test_config.json"):
        print("  ✓ 配置保存成功")
        
        # 加载配置
        tool2 = FlashToolSimple("modules.json")
        tool2.load_configuration()
        if tool2.load_config("test_config.json"):
            print("  ✓ 配置加载成功")
            print(f"    选中模块: {len(tool2.config.selected_modules)} 个")
            
            # 清理测试文件
            if os.path.exists("test_config.json"):
                os.remove("test_config.json")
            return True
    
    return False

def main():
    """运行所有测试"""
    print("=" * 60)
    print("ESP32-S3 固件烧录工具 - 测试套件")
    print("=" * 60)
    
    tests = [
        ("配置加载", test_load_configuration),
        ("依赖解析", test_dependency_resolution),
        ("报告生成", test_report_generation),
        ("配置保存加载", test_config_save_load),
    ]
    
    passed = 0
    failed = 0
    
    for test_name, test_func in tests:
        try:
            if test_func():
                passed += 1
                print(f"\n✓ {test_name} 测试通过")
            else:
                failed += 1
                print(f"\n✗ {test_name} 测试失败")
        except Exception as e:
            failed += 1
            print(f"\n✗ {test_name} 测试出错: {e}")
    
    print("\n" + "=" * 60)
    print(f"测试结果: {passed} 通过, {failed} 失败")
    print("=" * 60)
    
    return failed == 0

if __name__ == "__main__":
    success = main()
    sys.exit(0 if success else 1)
