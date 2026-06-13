#pragma once

#include <cstdint>
#include <string>

class Display;
class Theme;

class SceneEmotionController {
public:
    bool ApplyDirectEmotion(Display* display, const char* scene_key, const char* emotion);
    bool ApplySharedEmotion(Display* display, const char* scene_key, const char* emotion);
    void Reset();

private:
    enum class EmotionMode : uint8_t {
        kNone = 0,
        kDirect,
        kShared,
    };

    bool ApplyEmotion(Display* display, EmotionMode mode, const char* scene_key, const char* emotion);

    EmotionMode mode_ = EmotionMode::kNone;
    Theme* theme_ = nullptr;
    std::string scene_key_;
    std::string emotion_;
};
