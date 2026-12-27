# OpenJPH 0.33.0

Mango vendors the contents of src/core (excluding CMakeLists.txt) and LICENSE
from [OpenJPH 0.33.0](https://github.com/aous72/OpenJPH/releases/tag/0.33.0).
The local CMakeLists.txt builds a private object library for mango-image.
The upstream command line tools, tests and packaging files are omitted.

`IMAGE_FORMAT_HTJ2K` defaults to ON. It enables HTJ2K32, HTJ2K256 and LJ2K
in `IMAGE_FORMAT_EXR` and standalone JPH/JHC decoding in `IMAGE_FORMAT_JP2`.
Setting it to OFF skips OpenJPH entirely and leaves classic JPEG 2000 to OpenJPEG.
