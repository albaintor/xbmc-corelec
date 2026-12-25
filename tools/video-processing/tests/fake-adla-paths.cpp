// SPDX-License-Identifier: GPL-2.0-or-later
// Linked only into the test module, never into the shipped extension.
#include <cstring>
#include <cstdlib>

extern "C" int __real_access(const char*,int);
extern "C" void* __real_dlopen(const char*,int);
extern "C" int __wrap_access(const char* path,int mode)
{
  if(!std::strcmp(path,"/dev/adla0") || !std::strcmp(path,"/usr/lib/librife-adla.so") ||
     !std::strncmp(path,"/usr/share/am9/rife/",20))
    return 0;
  return __real_access(path,mode);
}
extern "C" void* __wrap_dlopen(const char* path,int flags)
{
  if(path && !std::strcmp(path,"/usr/lib/librife-adla.so"))
    return __real_dlopen(std::getenv("AM9_FAKE_RUNTIME"),flags);
  return __real_dlopen(path,flags);
}
