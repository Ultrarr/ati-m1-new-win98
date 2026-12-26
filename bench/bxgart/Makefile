# PCIMP.PCI for a 440BX in the emulator (docs/DRIVER.md, "AGP")
PCIMP.PCI: bxgart.c bxgart.def pcidll.def
	i686-w64-mingw32-dlltool -d pcidll.def -l libpcidll.a
	i686-w64-mingw32-gcc -O2 -march=pentium -std=gnu11 -ffreestanding -nostdlib -Wall -Wextra -shared -s \
	  -Wl,--subsystem,native -Wl,-e,_DriverEntry@8 -Wl,--image-base,0x10000 -Wl,--enable-reloc-section \
	  -o $@ bxgart.c bxgart.def libpcidll.a -lntoskrnl -lgcc
