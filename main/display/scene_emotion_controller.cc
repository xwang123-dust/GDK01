#include "scene_emotion_controller.h"

#include "display.h"

bool SceneEmotionController::ApplyDirectEmotion(Display* display, const char* scene_key, const char* emotion) {
    return ApplyEmotion(display, EmotionMode::kDirect, scene_key, emotion);
}

bool SceneEmotionController::ApplySharedEmotion(Display* display, const char* scene_key, const char* emotion) {
    return ApplyEmotion(display, EmotionMode::kShared, scene_key, emotion);
}

void SceneEmotionController::Reset() {
    mode_ = EmotionMode::kNone;
    theme_ = nullptr;
    scene_key_.clear();
    emotion_.clear();
}

bool SceneEmotionController::ApplyEmotion(Display* display,
                                          EmotionMode mode,
                                          const char* scene_key,
                                          const char* emotion) {
    if (display == nullptr || scene_key == nullptr || scene_key[0] == '\0' || emotion == nullptr) {
        return false;
    }

    Theme* current_theme = display->GetTheme();
    if (mode_ == mode && theme_ == current_theme && scene_key_ == scene_key && emotion_ == emotion) {
        return false;
    }

    if (mode == EmotionMode::kShared) {
        display->SetSharedEmotion(emotion);
    } else {
        display->SetEmotion(emotion);
    }

    mode_ = mode;
    theme_ = current_theme;
    scene_key_ = scene_key;
    emotion_ = emotion;
    return true;
}
