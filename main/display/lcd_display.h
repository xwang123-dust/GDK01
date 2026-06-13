#ifndef LCD_DISPLAY_H
#define LCD_DISPLAY_H

#include "lvgl_display.h"
#if !defined(XIAOZHI_DISABLE_GIF_AVI)
#include "gif/lvgl_gif.h"
#include "avi/lvgl_avi.h"
#endif

#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>
#include <font_emoji.h>

#include <atomic>
#include <memory>

#define PREVIEW_IMAGE_DURATION_MS 5000

class LvglGif;
class LvglAvi;

typedef bool (*display_pre_flush_wait_cb_t)(void* user_ctx);

typedef struct {
    bool enabled;
    display_pre_flush_wait_cb_t wait_cb;
    void* user_ctx;
} lcd_flush_sync_cfg_t;

class LcdDisplay : public LvglDisplay {
protected:
    esp_lcd_panel_io_handle_t panel_io_ = nullptr;
    esp_lcd_panel_handle_t panel_ = nullptr;
    
    lv_draw_buf_t draw_buf_;
    lv_obj_t* top_bar_ = nullptr;
    lv_obj_t* status_bar_ = nullptr;
    lv_obj_t* content_ = nullptr;
    lv_obj_t* container_ = nullptr;
    lv_obj_t* side_bar_ = nullptr;
    lv_obj_t* bottom_bar_ = nullptr;
    lv_obj_t* preview_image_ = nullptr;
    lv_obj_t* emoji_label_ = nullptr;
    lv_obj_t* emoji_image_ = nullptr;
#if !defined(XIAOZHI_DISABLE_GIF_AVI)
    std::unique_ptr<LvglGif> gif_controller_ = nullptr;
    std::unique_ptr<LvglAvi> avi_controller_ = nullptr;
#endif
    lv_obj_t* emoji_box_ = nullptr;
    lv_obj_t* chat_message_label_ = nullptr;
    lv_obj_t* animation_canvas_ = nullptr;
    esp_timer_handle_t preview_timer_ = nullptr;
    std::unique_ptr<LvglImage> preview_image_cached_ = nullptr;
    bool hide_subtitle_ = false;  // Control whether to hide chat messages/subtitles
    bool direct_render_mode_ = false;
    bool patch_canvas_mode_ = false;
    bool direct_render_swap_bytes_ = false;
    lcd_flush_sync_cfg_t direct_render_sync_cfg_ = {};
    uint8_t* direct_render_buffer_ = nullptr;
    size_t direct_render_buffer_size_ = 0;
    lv_draw_buf_t animation_canvas_draw_buf_ = {};
    uint8_t* animation_canvas_bound_buffer_ = nullptr;
    size_t animation_canvas_bound_buffer_size_ = 0;
    uint16_t animation_canvas_width_ = 0;
    uint16_t animation_canvas_height_ = 0;

    void InitializeLcdThemes();
    void SetupUI();
    void ConfigureDirectRender(bool enabled, bool swap_bytes, const lcd_flush_sync_cfg_t* sync_cfg);
    void ConfigurePatchCanvasMode(bool enabled);
    bool RenderFrameDirect(const lv_img_dsc_t* frame);
    void ClearDirectFrame(uint16_t rgb565_color = 0);
    virtual bool Lock(int timeout_ms = 0) override;
    virtual void Unlock() override;
private:
    bool use_shared_avi_ = false;  // 新增：标志当前是否处于共享模式

protected:
    // Add protected constructor
    LcdDisplay(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_handle_t panel, int width, int height);
    
public:
    ~LcdDisplay();
    bool SetPanelPower(bool on);
    bool BindAnimationCanvasBuffer(uint8_t* buffer, size_t buffer_size, uint16_t width, uint16_t height);
    void InvalidateAnimationArea(const lv_area_t& area);
    virtual void SetStatus(const char* status) override;
    virtual void ShowNotification(const char* notification, int duration_ms = 3000) override;
    virtual void ShowNotification(const std::string& notification, int duration_ms = 3000) override;
    virtual void UpdateStatusBar(bool update_all = false) override;
    virtual void SetEmotion(const char* emotion) override;
    virtual void SetChatMessage(const char* role, const char* content) override; 
    virtual void SetPreviewImage(std::unique_ptr<LvglImage> image) override;

    // Add theme switching function
    virtual void SetTheme(Theme* theme) override;
    
    // Set whether to hide chat messages/subtitles
    void SetHideSubtitle(bool hide);

    // 新增：获取当前活动的 AVI 播放器（可能为 nullptr）
#if !defined(XIAOZHI_DISABLE_GIF_AVI)
    LvglAvi* GetPlayingAvi() const { return avi_controller_.get(); }
#else
    LvglAvi* GetPlayingAvi() const { return nullptr; }
#endif
    // 新增：供 DisplayManager 调用的共享模式接口
    void EnterSharedMode(const lv_img_dsc_t* frame);      // 进入共享模式，显示指定帧
    void ExitSharedMode();                                 // 退出共享模式，恢复默认显示
    void UpdateSharedFrame(const lv_img_dsc_t* frame);    // 更新共享帧（仅在共享模式下有效）
    bool IsInSharedMode() const;                           // 查询是否处于共享模式
};

// SPI LCD display
class SpiLcdDisplay : public LcdDisplay {
public:
    SpiLcdDisplay(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_handle_t panel,
                  int width, int height, int offset_x, int offset_y,
                  bool mirror_x, bool mirror_y, bool swap_xy);
};

// RGB LCD display
class RgbLcdDisplay : public LcdDisplay {
public:
    RgbLcdDisplay(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_handle_t panel,
                  int width, int height, int offset_x, int offset_y,
                  bool mirror_x, bool mirror_y, bool swap_xy);
};

// MIPI LCD display
class MipiLcdDisplay : public LcdDisplay {
public:
    MipiLcdDisplay(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_handle_t panel,
                   int width, int height, int offset_x, int offset_y,
                   bool mirror_x, bool mirror_y, bool swap_xy);
};

#endif // LCD_DISPLAY_H
