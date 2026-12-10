setenv bootargs 'console=ttyS0 root=/dev/vda rw'

setenv kernel_pflash 0x20400000
setenv kernel_addr   0x84000000
setenv kernel_size   0x1500000

setenv dtb_pflash    0x20086000
setenv dtb_addr      0x83000000

cp.b ${dtb_pflash} ${dtb_addr} 0x4000
cp.b ${kernel_pflash} ${kernel_addr} ${kernel_size}
booti ${kernel_addr} - ${dtb_addr}
