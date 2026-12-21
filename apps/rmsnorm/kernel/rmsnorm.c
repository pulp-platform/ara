// Copyright 2026 ETH Zurich and University of Bologna.
//
// SPDX-License-Identifier: Apache-2.0
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//    http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

// Author: Hong Pang <hopang@iis.ee.ethz.ch>

#include <math.h>

#include "rmsnorm.h"

// VCD window trigger
extern int64_t event_trigger;

// Fixed registers: v8 accumulator, v16 data, v24 gamma / reduction
void rmsnorm_vec(const float *x, const float *gamma, float *y, uint64_t rows,
                 uint64_t d, float eps) {
  size_t vlmax, vl;
  asm volatile("vsetvli %0, zero, e32, m8, ta, ma" : "=r"(vlmax) :: "vl", "vtype");
  size_t rvl = d < vlmax ? d : vlmax;

  for (uint64_t r = 0; r < rows; ++r) {
#ifdef VCD_DUMP
    // VCD window: one whole row, the fifth (needs rows >= 6)
    if (r == 4)
      *(volatile int64_t *)&event_trigger = +1;
    if (r == 5)
      *(volatile int64_t *)&event_trigger = -1;
#endif
    // Sum of squares
    asm volatile("vsetvli zero, %0, e32, m8, ta, ma" ::"r"(vlmax) : "vl", "vtype");
    asm volatile("vmv.v.i v8, 0" ::: "v8", "v9", "v10", "v11", "v12", "v13", "v14", "v15");
    const float *p = x;
    for (size_t n = d; n > 0; n -= vl, p += vl) {
      asm volatile("vsetvli %0, %1, e32, m8, tu, ma" : "=r"(vl) : "r"(n) : "vl", "vtype");
      asm volatile("vle32.v v16, (%0)" ::"r"(p) : "memory", "v16", "v17", "v18", "v19", "v20", "v21", "v22", "v23");
      asm volatile("vfmacc.vv v8, v16, v16" ::: "v8", "v9", "v10", "v11", "v12", "v13", "v14", "v15");
    }
    float sum;
    asm volatile("vsetvli zero, %0, e32, m8, ta, ma" ::"r"(rvl) : "vl", "vtype");
    asm volatile("vmv.s.x v24, zero" ::: "v24", "v25", "v26", "v27", "v28", "v29", "v30", "v31");
    asm volatile("vfredusum.vs v24, v8, v24" ::: "v24", "v25", "v26", "v27", "v28", "v29", "v30", "v31");
    asm volatile("vfmv.f.s %0, v24" : "=f"(sum));
    float scale = 1.f / sqrtf(sum / d + eps);

    // Normalize and scale
    const float *g = gamma;
    for (size_t n = d; n > 0; n -= vl, x += vl, g += vl, y += vl) {
      asm volatile("vsetvli %0, %1, e32, m8, ta, ma" : "=r"(vl) : "r"(n) : "vl", "vtype");
      asm volatile("vle32.v v16, (%0)" ::"r"(x) : "memory", "v16", "v17", "v18", "v19", "v20", "v21", "v22", "v23");
      asm volatile("vle32.v v24, (%0)" ::"r"(g) : "memory", "v24", "v25", "v26", "v27", "v28", "v29", "v30", "v31");
      asm volatile("vfmul.vf v16, v16, %0" ::"f"(scale) : "v16", "v17", "v18", "v19", "v20", "v21", "v22", "v23");
      asm volatile("vfmul.vv v16, v16, v24" ::: "v16", "v17", "v18", "v19", "v20", "v21", "v22", "v23");
      asm volatile("vse32.v v16, (%0)" ::"r"(y) : "memory");
    }
  }
}
