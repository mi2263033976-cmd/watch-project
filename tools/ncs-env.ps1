# ncs-env.ps1 - nRF Connect SDK v3.2.5 toolchain environment
# usage:  . D:\32_watch_project\tools\ncs-env.ps1
$tc  = 'D:\ncs\toolchains\fd21892d0f'
$sdk = 'D:\ncs\v3.2.5'

$env:PATH = "$tc\mingw64\bin;$tc\bin;$tc\opt\bin;$tc\opt\bin\Scripts;$tc\opt\nanopb\generator-bin;$tc\nrfutil\bin;$tc\opt\zephyr-sdk\arm-zephyr-eabi\bin;$tc\opt\zephyr-sdk\riscv64-zephyr-elf\bin;" + $env:PATH
$env:PYTHONPATH               = "$tc\opt\bin;$tc\opt\bin\Lib;$tc\opt\bin\Lib\site-packages"
$env:NRFUTIL_HOME             = "$tc\nrfutil\home"
$env:ZEPHYR_TOOLCHAIN_VARIANT = 'zephyr'
$env:ZEPHYR_SDK_INSTALL_DIR   = "$tc\opt\zephyr-sdk"
$env:ZEPHYR_BASE              = "$sdk\zephyr"
