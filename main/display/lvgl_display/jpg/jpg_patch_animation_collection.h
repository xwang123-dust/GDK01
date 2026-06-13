#pragma once

#include "display.h"

#include <map>
#include <memory>
#include <string>

class JpgPatchAnimationCollection {
public:
    void AddAnimation(const std::string& name, const JpgPatchAnimationDescriptor& animation);
    const JpgPatchAnimationDescriptor* GetAnimation(const char* name) const;

private:
    std::map<std::string, JpgPatchAnimationDescriptor> animations_;
};
