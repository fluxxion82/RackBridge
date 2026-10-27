# Third-party code

Header-only libraries vendored verbatim; nothing here is patched. To update one, replace the file and
refresh its hash below (`shasum -a 256 <file>`).

| Library | Version | License | File | Origin |
|---|---|---|---|---|
| nlohmann/json | 3.11.2 | MIT | `third_party/nlohmann/json.hpp` | Copied byte for byte from iPlug2's `Dependencies/Extras/nlohmann/json.hpp` (the single-include header of the upstream v3.11.2 release, <https://github.com/nlohmann/json>). The hash below matches that copy. |
| doctest | 2.4.11 | MIT | `third_party/doctest/doctest.h` | The single header of the upstream v2.4.11 release, <https://github.com/doctest/doctest>. Only the test executable uses it. |

SHA-256 of the files as committed:

```
819fcdfd48fa88719f4854f54f25a0fda014ce8875c1b765d3fea3f2fca5283f  third_party/nlohmann/json.hpp
44faa038e9c3f9728efbda143748d01124ea0a27f4bf78f35a15d8fab2e039fb  third_party/doctest/doctest.h
```
