// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "VideoProcessingModule.h"
#include <map>
#include <mutex>
#include <string>

namespace VideoProcessing
{
class Registry
{
public:
  static std::shared_ptr<Module> Open(const std::string& id,const std::string& path,
                                      const KODI_VP_HOST& host)
  {
    std::lock_guard lock(Mutex());
    auto& weak=Modules()[id];
    if(auto module=weak.lock())return module;
    auto module=std::make_shared<Module>();
    if(!module->Open(path.c_str(),host))return {};
    weak=module;
    return module;
  }

  static bool InUse(const std::string& id)
  {
    std::lock_guard lock(Mutex());
    const auto it=Modules().find(id);
    return it!=Modules().end() && !it->second.expired();
  }

private:
  static std::mutex& Mutex()
  {
    static std::mutex mutex;
    return mutex;
  }
  static std::map<std::string,std::weak_ptr<Module>>& Modules()
  {
    static std::map<std::string,std::weak_ptr<Module>> modules;
    return modules;
  }
};
}
