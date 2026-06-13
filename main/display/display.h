#ifndef DISPLAY_H
#define DISPLAY_H

#include "emoji_collection.h"

#ifndef CONFIG_USE_EMOTE_MESSAGE_STYLE
#define HAVE_LVGL 1
#include <lvgl.h>
#endif

#include <esp_timer.h>
#include <esp_log.h>
#include <esp_pm.h>

#include <string>
#include <chrono>
#include <vector>

struct JpgFrameView {
    const uint8_t* data = nullptr;
    size_t size = 0;
};

struct JpgSequenceDescriptor {
    std::vector<JpgFrameView> frames;
    uint32_t fps = 15;
    int loop_count = 0;
};

struct JpgPatchRect {
    uint16_t x = 0;
    uint16_t y = 0;
    uint16_t width = 0;
    uint16_t height = 0;
};

struct JpgPatchItem {
    JpgPatchRect rect;
    JpgFrameView jpg;
};

struct JpgPatchFrame {
    std::vector<JpgPatchItem> patches;
};

struct JpgPatchAnimationDescriptor {
    uint16_t canvas_width = 0;
    uint16_t canvas_height = 0;
    JpgFrameView first_frame;
    std::vector<JpgPatchFrame> frames;
    uint32_t fps = 15;
    int loop_count = 0;
};

class Theme {
public:
    Theme(const std::string& name) : name_(name) {}
    virtual ~Theme() = default;

    inline std::string name() const { return name_; }
private:
    std::string name_;
};

class Display {
public:
    Display();
    virtual ~Display();

    virtual void SetStatus(const char* status);
    virtual void ShowNotification(const char* notification, int duration_ms = 3000);
    virtual void ShowNotification(const std::string &notification, int duration_ms = 3000);
    virtual void SetEmotion(const char* emotion);
    virtual void SetSharedEmotion(const char* emotion) { SetEmotion(emotion); }
    virtual void SetSharedJpgSequence(const JpgSequenceDescriptor& sequence) {}
    virtual void SetDualJpgSequence(const JpgSequenceDescriptor& left, const JpgSequenceDescriptor& right) {}
    virtual void SetSharedJpgPatchAnimation(const JpgPatchAnimationDescriptor& animation) {}
    virtual void SetDualJpgPatchAnimation(const JpgPatchAnimationDescriptor& left, const JpgPatchAnimationDescriptor& right) {}
    virtual void SetChatMessage(const char* role, const char* content);
    virtual void SetTheme(Theme* theme);
    virtual Theme* GetTheme() { return current_theme_; }
    virtual void UpdateStatusBar(bool update_all = false);
    virtual void SetPowerSaveMode(bool on);

    inline int width() const { return width_; }
    inline int height() const { return height_; }

protected:
    int width_ = 0;
    int height_ = 0;

    Theme* current_theme_ = nullptr;

    friend class DisplayLockGuard;
    virtual bool Lock(int timeout_ms = 0) = 0;
    virtual void Unlock() = 0;
};


class DisplayLockGuard {
public:
    DisplayLockGuard(Display *display) : display_(display) {
        if (!display_->Lock(30000)) {
            ESP_LOGE("Display", "Failed to lock display");
        }
    }
    ~DisplayLockGuard() {
        display_->Unlock();
    }

private:
    Display *display_;
};

class NoDisplay : public Display {
private:
    virtual void SetStatus(const char* status) override { (void)status; }
    virtual void ShowNotification(const char* notification, int duration_ms = 3000) override {
        (void)notification;
        (void)duration_ms;
    }
    virtual void ShowNotification(const std::string& notification, int duration_ms = 3000) override {
        (void)notification;
        (void)duration_ms;
    }
    virtual void SetEmotion(const char* emotion) override { (void)emotion; }
    virtual void SetSharedEmotion(const char* emotion) override { (void)emotion; }
    virtual void SetSharedJpgSequence(const JpgSequenceDescriptor& sequence) override { (void)sequence; }
    virtual void SetDualJpgSequence(const JpgSequenceDescriptor& left, const JpgSequenceDescriptor& right) override {
        (void)left;
        (void)right;
    }
    virtual void SetSharedJpgPatchAnimation(const JpgPatchAnimationDescriptor& animation) override { (void)animation; }
    virtual void SetDualJpgPatchAnimation(const JpgPatchAnimationDescriptor& left,
                                          const JpgPatchAnimationDescriptor& right) override {
        (void)left;
        (void)right;
    }
    virtual void SetChatMessage(const char* role, const char* content) override {
        (void)role;
        (void)content;
    }
    virtual void SetTheme(Theme* theme) override { current_theme_ = theme; }
    virtual void UpdateStatusBar(bool update_all = false) override { (void)update_all; }
    virtual void SetPowerSaveMode(bool on) override { (void)on; }
    virtual bool Lock(int timeout_ms = 0) override {
        (void)timeout_ms;
        return true;
    }
    virtual void Unlock() override {}
};

#endif
