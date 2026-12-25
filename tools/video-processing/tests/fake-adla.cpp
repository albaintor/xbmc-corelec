// SPDX-License-Identifier: GPL-2.0-or-later
// Deterministic fake SDK: exercises the asynchronous call/lifetime contract,
// not NPU numerical quality or hardware throughput.
#include <algorithm>
#include <cstdlib>

extern "C" void* am9_create_v2(const char*,int w)
{
  return new int(w);
}
extern "C" int am9_infer_at(void* context,const float*,float* out,float)
{
  const auto w=*static_cast<int*>(context);
  std::fill_n(out,w*(w/2)*8,0.f);
  return 0;
}
extern "C" void am9_destroy(void* context)
{
  delete static_cast<int*>(context);
}
