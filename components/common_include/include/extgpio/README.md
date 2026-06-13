# ExtGPIO Fabric README

## 1. 设计目标

`Fabric` 用来统一控制多个 GPIO 扩展芯片（如 AW95xx、ET6408），让业务层只操作“逻辑线（line）”，不再直接依赖具体芯片类型。

---

## 2. 核心概念

### 2.1 Provider

`ExtGpioProvider` 是芯片适配接口。  
每个扩展芯片实现一份适配器，把芯片 API 映射为统一能力：

- `SetDirection`
- `Write`
- `Read`
- `SetPolarityInversion`
- `SetInterrupt`

### 2.2 Line

`Line` 是逻辑引脚，映射关系：

`line_id -> provider_id + pin + active_high`

业务代码只操作 `line_id`，由 Fabric 路由到对应芯片 pin。

### 2.3 Init Table

支持两种初始化表：

1. `extgpio_pin_init_entry_t`（Provider 物理 pin 初始化）  
字段：`pin, dir, level, inv`，`-1` 表示跳过

2. `extgpio_line_init_entry_t`（Line 逻辑初始化）  
字段：`line_id, dir, level, inv`，`-1` 表示跳过

---

## 3. 最小接入流程

1. 初始化扩展芯片对象（AW95xx / ET6408）。
2. 创建对应 provider adapter，并 `Bind(芯片实例)`。
3. `fabric.RegisterProvider(provider_id, adapter)`。
4. `fabric.ApplyProviderInitTable(...)`。
5. 注册 line 映射：`fabric.RegisterLine(...)`。
6. `fabric.ApplyLineInitTable(...)`。

---

## 4. 运行时调用示例

### 4.1 控制 line

```cpp
auto* fabric = Board::GetInstance().GetGpioFabric();
fabric->SetLineDirection(EXT_LINE_LED_CTRL, ExtGpioDirection::kOutput);
fabric->WriteLine(EXT_LINE_LED_CTRL, true);   // true = logical active
```

### 4.2 读取 line

```cpp
bool active = false;
if (fabric->ReadLine(EXT_LINE_SENSOR_IRQ0, &active)) {
    // use active
}
```

### 4.3 中断回调

```cpp
fabric->SetLineDirection(EXT_LINE_NFC_IRQ, ExtGpioDirection::kInput);
fabric->AttachInterrupt(EXT_LINE_NFC_IRQ, ExtGpioInterruptEdge::kBoth, [](bool active) {
    if (active) {
        // irq active
    }
});
```

---

## 5. 当前工程接入位置

- 接口定义：`components/common_include/include/extgpio/gpio_fabric.h`
- 板级接入示例：`main/boards/waveshare-s3-dualeye-lcd-1.28/`
- 已迁移业务示例：`components/fm17622/`

> 说明：`power_manager.h` 当前未集成到板级流程，先按 Fabric-only 模式使用。
