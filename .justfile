set windows-shell := ['pwsh', '-NoProfile', '-Command']

qt_root := env_var_or_default('EVANESCO_QT_ROOT', 'C:/Qt/6.12.0/llvm-mingw_64')
llvm_mingw_root := env_var_or_default('EVANESCO_LLVM_MINGW_ROOT', 'C:/Qt/Tools/llvm-mingw2217_64')
inno_compiler := env_var_or_default('EVANESCO_ISCC', 'C:/Program Files (x86)/Inno Setup 6/ISCC.exe')

export PATH := llvm_mingw_root + '/bin;' + qt_root + '/bin;' + env_var('PATH')

build:
    cmake -S . -B build/just-release -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF '-DCMAKE_CXX_COMPILER={{llvm_mingw_root}}/bin/clang++.exe' '-DCMAKE_PREFIX_PATH={{qt_root}}'
    cmake --build build/just-release --parallel
    cmake --install build/just-release --prefix build/deploy
    @Write-Output 'Run build/deploy/Evanesco.exe (the build/just-release binary has no bundled runtime).'

test:
    cmake -S . -B build/just-test -G Ninja -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON '-DCMAKE_CXX_COMPILER={{llvm_mingw_root}}/bin/clang++.exe' '-DCMAKE_PREFIX_PATH={{qt_root}}'
    cmake --build build/just-test --parallel
    ctest --test-dir build/just-test --output-on-failure

deploy: build

installer: deploy
    & '{{inno_compiler}}' '/Obuild/installer' 'Evanesco.iss'
