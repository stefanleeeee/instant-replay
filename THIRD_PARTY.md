# Third-party notices
The MIT license covers original Instant Replay code and artwork only. Runtime DLLs can be replaced by compatible builds. For debugging modified libraries, reverse engineering of this application is permitted.

* FFmpeg n8.1.4-43-gfc652537fd, shared LGPL build, avcodec, avformat, avutil, swresample and swscale. See licenses/FFmpeg-LGPL.txt and licenses/GPL-3.0.txt. No local changes to FFmpeg. [FFmpeg source](https://github.com/FFmpeg/FFmpeg/tree/fc652537fd) · [Build recipes](https://github.com/BtbN/FFmpeg-Builds) · [Binary build](https://github.com/BtbN/FFmpeg-Builds/releases/tag/autobuild-2026-12-20-12-53).
* LLVM-MinGW 20240619 includes LLVM runtime libraries under Apache 2.0 with LLVM exceptions and MinGW-w64 components. See licenses/LLVM.txt and licenses/MinGW.txt. [Toolchain and source references](https://github.com/mstorsjo/llvm-mingw/releases/tag/20240619).
* GPU drivers and Windows system libraries are provided by the host and are not bundled.

Before public binary distribution, review the exact selected build, retain matching source archives and build scripts for the bundled libraries and their dependencies, and provide recipients access to them alongside binaries. A build from a different FFmpeg archive needs a fresh license and dependency review.
