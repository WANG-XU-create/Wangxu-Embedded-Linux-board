setenv bootargs 'console=ttyS0 earlycon=uart8250,mmio,0x10000000'

setenv kernel_pflash 0x20400000
setenv kernel_addr   0x84000000
setenv kernel_size   0x1500000

setenv dtb_pflash    0x20086000
setenv dtb_addr      0x83000000

setenv initrd_pflash 0x21900000
setenv initrd_addr   0x82000000
setenv initrd_size 0x13c4b5

cp.b ${dtb_pflash} ${dtb_addr} 0x4000
cp.b ${initrd_pflash} ${initrd_addr} ${initrd_size}
cp.b ${kernel_pflash} ${kernel_addr} ${kernel_size}
booti ${kernel_addr} ${initrd_addr}:${initrd_size} ${dtb_addr}
