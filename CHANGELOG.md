# Changelog

## [1.0.0-rc.1](https://github.com/hasirciogluhq/zigzag-engine/compare/v0.1.0...v1.0.0-rc.1) (2026-12-25)


### ci

* run on main and pull requests only ([ba2f820](https://github.com/hasirciogluhq/zigzag-engine/commit/ba2f820d96472dcae2a91b4efe126152e3a03757))


### Features

* dynamic meshes, scene depth for transparent materials and shadow atlas reads ([c5f9806](https://github.com/hasirciogluhq/zigzag-engine/commit/c5f9806650c77f72358c2ab415c872e41880842f))


### Bug fixes

* always load SDL3 as one shared library, also on a Mac without Homebrew's SDL3 ([9e8ce4c](https://github.com/hasirciogluhq/zigzag-engine/commit/9e8ce4cc07c5bd4f27d25ac398b4e76d89de6a33))
* draw with Vulkan on Windows by default, D3D12 has no shaders ([29c91a3](https://github.com/hasirciogluhq/zigzag-engine/commit/29c91a3800214b850f1c2dbd15fc73a452089d81))


### Build and packaging

* link libsodium as a shared library on Linux ([f0ad6a0](https://github.com/hasirciogluhq/zigzag-engine/commit/f0ad6a01097060bffdd1df2d3d61c2ec0ed6ce9d))
* pin the versions of the third-party libraries ([18c95a4](https://github.com/hasirciogluhq/zigzag-engine/commit/18c95a464b42b6c1cf0c386940b4a92a328d1d2b))
* take SDL's X11 and Wayland headers from the system on Linux ([dec916a](https://github.com/hasirciogluhq/zigzag-engine/commit/dec916a32531b517426c79873aade99b9842e3a0))


### Documentation

* describe the SDK, choosing modules and releases; ci: run xmake outside MSYS on Windows ([4a5a6ae](https://github.com/hasirciogluhq/zigzag-engine/commit/4a5a6ae06d30fec2404b6e0a2b66a4abce533955))
* say what CI proves on Linux and Windows ([1ff64c9](https://github.com/hasirciogluhq/zigzag-engine/commit/1ff64c97ba7436d3dfdb9d3ecf13a24e128559b8))
