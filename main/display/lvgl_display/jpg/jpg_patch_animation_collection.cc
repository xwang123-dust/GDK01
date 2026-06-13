#include "jpg_patch_animation_collection.h"

void JpgPatchAnimationCollection::AddAnimation(const std::string& name,
                                               const JpgPatchAnimationDescriptor& animation) {
    animations_[name] = animation;
}

const JpgPatchAnimationDescriptor* JpgPatchAnimationCollection::GetAnimation(const char* name) const {
    if (name == nullptr || name[0] == '\0') {
        return nullptr;
    }
    auto it = animations_.find(name);
    if (it == animations_.end()) {
        return nullptr;
    }
    return &it->second;
}
