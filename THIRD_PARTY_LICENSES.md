# Third-party licenses

The `third_party/` directory contains unmodified reference header files from GPU vendor SDKs. They are kept for struct layout and constant reference only and are not `#include`d during compilation.

Each header retains its original copyright and license notice.

## 1. NVIDIA NVAPI headers

Files:
- `third_party/nvapi.h`
- `third_party/nvapi_interface.h`
- `third_party/nvapi_lite_common.h`
- `third_party/nvapi_lite_salend.h`
- `third_party/nvapi_lite_salstart.h`
- `third_party/nvapi_lite_sli.h`
- `third_party/nvapi_lite_stereo.h`
- `third_party/nvapi_lite_surround.h`

License: MIT (`SPDX-License-Identifier: MIT`)  
Copyright (c) 2019-2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.

```text
Permission is hereby granted, free of charge, to any person obtaining a
copy of this software and associated documentation files (the "Software"),
to deal in the Software without restriction, including without limitation
the rights to use, copy, modify, merge, publish, distribute, sublicense,
and/or sell copies of the Software, and to permit persons to whom the
Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
DEALINGS IN THE SOFTWARE.
```

## 2. AMD Display Library (ADL) headers

Files:
- `third_party/adl/adl_defines.h`
- `third_party/adl/adl_sdk.h`
- `third_party/adl/adl_structures.h`

License: MIT  
Copyright (c) 2016 - 2022 Advanced Micro Devices, Inc. All rights reserved.

```text
Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

## 3. Intel Graphics Control Library (IGCL) header

File:
- `third_party/igcl/igcl_api.h`

License: Governed by Intel's license notice in the file header (see the Intel IGCL SDK / `intel/drivers.gpu.control-library` license terms before redistributing publicly).  
Copyright (C) 2025 Intel Corporation.

Original header notice preserved verbatim:

```text
Copyright (C) 2025 Intel Corporation
This software and the related documents are Intel copyrighted materials, and
your use of them is governed by the express license under which they were
provided to you ("License"). Unless the License provides otherwise, you may
not use, modify, copy, publish, distribute, disclose or transmit this software
or the related documents without Intel's prior written permission. This software
and the related documents are provided as is, with no express or implied
warranties, other than those that are expressly stated in the License.
```
