## [0.8.1](https://github.com/ak5k/reallm/compare/v0.8.0...v0.8.1) (2026-12-17)

### Bug Fixes

* **reallm:** handle undo and cleared parameter changes ([8b31b1c](https://github.com/ak5k/reallm/commit/8b31b1ca428c0fd9b7cf9d13d1cae93be11cba8d))
* **reallm:** keep deeply nested routing fast ([1d5afc5](https://github.com/ak5k/reallm/commit/1d5afc5b6757be0429fece23dcfdec9c010db9e5))
* **reallm:** respect plugins and fx chains that the user bypassed ([cbd8d88](https://github.com/ak5k/reallm/commit/cbd8d8865b92ae43206eb587908e28621d209046))
* **reallm:** restore pdc modes, parameters, and automation reliably ([0490678](https://github.com/ak5k/reallm/commit/0490678d850a687f2eb00ae9b50e0648396c1eb3))
* **reallm:** run each cycle at once and restore everything it changed ([e9339e9](https://github.com/ak5k/reallm/commit/e9339e9c9fc082838f8bd9ab0d7cc9e7da164022))

# [0.8.0](https://github.com/ak5k/reallm/compare/v0.7.0...v0.8.0) (2026-05-04)


### Bug Fixes

* **cmake:** change target_compile_options from PRIVATE to PUBLIC for MSVC ([c478d81](https://github.com/ak5k/reallm/commit/c478d812f1620e185c9f24d600ca7d4136901d16))
* **rc:** test ([87c10c2](https://github.com/ak5k/reallm/commit/87c10c2d4042254897b962ba220e6cecfa1f0a7d))
* **rc:** test ([799a4c0](https://github.com/ak5k/reallm/commit/799a4c0797d3fb4039fb73fc5b93adb43ab639bb))
* **rc:** test ([d6a8b11](https://github.com/ak5k/reallm/commit/d6a8b1179f8da8c163945f9858638b08d6712228))
* **rc:** test ([1b270d9](https://github.com/ak5k/reallm/commit/1b270d959612527a496499a0e4eeab678521082f))
* **rc:** test ([c24d8d0](https://github.com/ak5k/reallm/commit/c24d8d0a2aaf5ed5a67e19f476b32a8bafad5dfe))
* **reallm:** fix path tracking by popping visited nodes in dfs function ([5513a0e](https://github.com/ak5k/reallm/commit/5513a0e7a84b3fadcce1250cb46a18728c1647bd))
* **reallm:** test ([8530cd2](https://github.com/ak5k/reallm/commit/8530cd262bf31f2652ce79f7bd626931c7df3d28))
* **reallm:** test ([4be1364](https://github.com/ak5k/reallm/commit/4be1364c42710a4e8c2d48a549f57d974d77ba6a))
* **reallm:** test ([166e705](https://github.com/ak5k/reallm/commit/166e705586e2a5e16505feaa1259b9afbd9a212a))
* **reallm:** test ([ecb5694](https://github.com/ak5k/reallm/commit/ecb569457fb007b42e061bf9ec19dbc05981513c))
* **workflow:** run semantic-release without package.json ([1ce1602](https://github.com/ak5k/reallm/commit/1ce1602d5bd4955d96f3419396ab08ea46abf0fb))


### Features

* **ci:** add macOS notarization and packaging support in workflows ([5ed9949](https://github.com/ak5k/reallm/commit/5ed99499d95f57b2bf2b3fa5865f2b28728c711e))
* **cmake:** add clang-tidy integration for project targets ([39db07c](https://github.com/ak5k/reallm/commit/39db07c2318605b973493137c7a87f1ab76f5b99))
* **cmake:** add common output directory for CPack-generated packages ([f9ada28](https://github.com/ak5k/reallm/commit/f9ada281568c4af16f9bbd05ab06b563ca8a027f))
* **cmake:** add cpack configuration and install options for REAPER plugin ([312333d](https://github.com/ak5k/reallm/commit/312333d5ff7623a46ddd760c043bffeb0c22b535))
* **reallm:** release ([04e22e0](https://github.com/ak5k/reallm/commit/04e22e08bbc7b144b80fd45c0a4b663f00da780b))
* **release:** add support for bumping RC versions and updating existing release assets ([9d7ed59](https://github.com/ak5k/reallm/commit/9d7ed592c29201ef0a3f5e8c1cc23bf240d140bc))
* **release:** enable signing of Windows artifacts in release workflow ([c7f5736](https://github.com/ak5k/reallm/commit/c7f573619f390757c5a38c0ee5ab489921f8df09))
* **versioning:** add build and commit versioning to CMake configuration ([08ef0d6](https://github.com/ak5k/reallm/commit/08ef0d6e83334bab6dd42c2357125a179793b3d3))

# [0.8.0-refactor.3](https://github.com/ak5k/reallm/compare/v0.8.0-refactor.2...v0.8.0-refactor.3) (2026-05-04)


### Bug Fixes

* **reallm:** test ([8530cd2](https://github.com/ak5k/reallm/commit/8530cd262bf31f2652ce79f7bd626931c7df3d28))

# [0.8.0-refactor.2](https://github.com/ak5k/reallm/compare/v0.8.0-refactor.1...v0.8.0-refactor.2) (2026-05-04)


### Bug Fixes

* **reallm:** test ([4be1364](https://github.com/ak5k/reallm/commit/4be1364c42710a4e8c2d48a549f57d974d77ba6a))
* **reallm:** test ([166e705](https://github.com/ak5k/reallm/commit/166e705586e2a5e16505feaa1259b9afbd9a212a))

# [0.8.0-refactor.1](https://github.com/ak5k/reallm/compare/v0.7.0...v0.8.0-refactor.1) (2026-05-04)


### Bug Fixes

* **cmake:** change target_compile_options from PRIVATE to PUBLIC for MSVC ([c478d81](https://github.com/ak5k/reallm/commit/c478d812f1620e185c9f24d600ca7d4136901d16))
* **rc:** test ([87c10c2](https://github.com/ak5k/reallm/commit/87c10c2d4042254897b962ba220e6cecfa1f0a7d))
* **rc:** test ([799a4c0](https://github.com/ak5k/reallm/commit/799a4c0797d3fb4039fb73fc5b93adb43ab639bb))
* **rc:** test ([d6a8b11](https://github.com/ak5k/reallm/commit/d6a8b1179f8da8c163945f9858638b08d6712228))
* **rc:** test ([1b270d9](https://github.com/ak5k/reallm/commit/1b270d959612527a496499a0e4eeab678521082f))
* **rc:** test ([c24d8d0](https://github.com/ak5k/reallm/commit/c24d8d0a2aaf5ed5a67e19f476b32a8bafad5dfe))
* **reallm:** test ([ecb5694](https://github.com/ak5k/reallm/commit/ecb569457fb007b42e061bf9ec19dbc05981513c))


### Features

* **ci:** add macOS notarization and packaging support in workflows ([5ed9949](https://github.com/ak5k/reallm/commit/5ed99499d95f57b2bf2b3fa5865f2b28728c711e))
* **cmake:** add clang-tidy integration for project targets ([39db07c](https://github.com/ak5k/reallm/commit/39db07c2318605b973493137c7a87f1ab76f5b99))
* **cmake:** add common output directory for CPack-generated packages ([f9ada28](https://github.com/ak5k/reallm/commit/f9ada281568c4af16f9bbd05ab06b563ca8a027f))
* **cmake:** add cpack configuration and install options for REAPER plugin ([312333d](https://github.com/ak5k/reallm/commit/312333d5ff7623a46ddd760c043bffeb0c22b535))
* **reallm:** release ([04e22e0](https://github.com/ak5k/reallm/commit/04e22e08bbc7b144b80fd45c0a4b663f00da780b))
* **release:** add support for bumping RC versions and updating existing release assets ([9d7ed59](https://github.com/ak5k/reallm/commit/9d7ed592c29201ef0a3f5e8c1cc23bf240d140bc))

# [0.8.0-refactor.1](https://github.com/ak5k/reallm/compare/v0.7.0...v0.8.0-refactor.1) (2026-05-04)


### Bug Fixes

* **cmake:** change target_compile_options from PRIVATE to PUBLIC for MSVC ([c478d81](https://github.com/ak5k/reallm/commit/c478d812f1620e185c9f24d600ca7d4136901d16))
* **rc:** test ([87c10c2](https://github.com/ak5k/reallm/commit/87c10c2d4042254897b962ba220e6cecfa1f0a7d))
* **rc:** test ([799a4c0](https://github.com/ak5k/reallm/commit/799a4c0797d3fb4039fb73fc5b93adb43ab639bb))
* **rc:** test ([d6a8b11](https://github.com/ak5k/reallm/commit/d6a8b1179f8da8c163945f9858638b08d6712228))
* **rc:** test ([1b270d9](https://github.com/ak5k/reallm/commit/1b270d959612527a496499a0e4eeab678521082f))
* **rc:** test ([c24d8d0](https://github.com/ak5k/reallm/commit/c24d8d0a2aaf5ed5a67e19f476b32a8bafad5dfe))
* **reallm:** test ([ecb5694](https://github.com/ak5k/reallm/commit/ecb569457fb007b42e061bf9ec19dbc05981513c))


### Features

* **ci:** add macOS notarization and packaging support in workflows ([5ed9949](https://github.com/ak5k/reallm/commit/5ed99499d95f57b2bf2b3fa5865f2b28728c711e))
* **cmake:** add clang-tidy integration for project targets ([39db07c](https://github.com/ak5k/reallm/commit/39db07c2318605b973493137c7a87f1ab76f5b99))
* **cmake:** add common output directory for CPack-generated packages ([f9ada28](https://github.com/ak5k/reallm/commit/f9ada281568c4af16f9bbd05ab06b563ca8a027f))
* **cmake:** add cpack configuration and install options for REAPER plugin ([312333d](https://github.com/ak5k/reallm/commit/312333d5ff7623a46ddd760c043bffeb0c22b535))
* **reallm:** release ([04e22e0](https://github.com/ak5k/reallm/commit/04e22e08bbc7b144b80fd45c0a4b663f00da780b))
* **release:** add support for bumping RC versions and updating existing release assets ([9d7ed59](https://github.com/ak5k/reallm/commit/9d7ed592c29201ef0a3f5e8c1cc23bf240d140bc))

# [0.8.0-rc.2](https://github.com/ak5k/reallm/compare/v0.8.0-rc.1...v0.8.0-rc.2) (2026-05-04)


### Bug Fixes

* **rc:** test ([87c10c2](https://github.com/ak5k/reallm/commit/87c10c2d4042254897b962ba220e6cecfa1f0a7d))
* **rc:** test ([799a4c0](https://github.com/ak5k/reallm/commit/799a4c0797d3fb4039fb73fc5b93adb43ab639bb))
* **rc:** test ([d6a8b11](https://github.com/ak5k/reallm/commit/d6a8b1179f8da8c163945f9858638b08d6712228))

# [0.8.0-rc.1](https://github.com/ak5k/reallm/compare/v0.7.0...v0.8.0-rc.1) (2026-05-04)


### Bug Fixes

* **rc:** test ([1b270d9](https://github.com/ak5k/reallm/commit/1b270d959612527a496499a0e4eeab678521082f))
* **rc:** test ([c24d8d0](https://github.com/ak5k/reallm/commit/c24d8d0a2aaf5ed5a67e19f476b32a8bafad5dfe))
* **reallm:** test ([ecb5694](https://github.com/ak5k/reallm/commit/ecb569457fb007b42e061bf9ec19dbc05981513c))


### Features

* **reallm:** release ([04e22e0](https://github.com/ak5k/reallm/commit/04e22e08bbc7b144b80fd45c0a4b663f00da780b))
* **release:** add support for bumping RC versions and updating existing release assets ([9d7ed59](https://github.com/ak5k/reallm/commit/9d7ed592c29201ef0a3f5e8c1cc23bf240d140bc))

# [0.8.0-rc.2](https://github.com/ak5k/reallm/compare/v0.8.0-rc.1...v0.8.0-rc.2) (2026-05-04)


### Bug Fixes

* **reallm:** test ([ecb5694](https://github.com/ak5k/reallm/commit/ecb569457fb007b42e061bf9ec19dbc05981513c))

# [0.8.0-rc.1](https://github.com/ak5k/reallm/compare/v0.7.0...v0.8.0-rc.1) (2026-05-04)


### Features

* **reallm:** release ([04e22e0](https://github.com/ak5k/reallm/commit/04e22e08bbc7b144b80fd45c0a4b663f00da780b))
