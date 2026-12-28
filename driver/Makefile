# ATIM1.DRV, ATIM1.VXD (Open Watcom), ATIM1DD.DLL and ATIM1GL.DLL (MinGW-w64) in build/.
# Open Watcom's wcc, wcc386, wasm, wlink, wlib and wrc must be on the PATH and
# WATCOM set; its linker must know the systems "windows", "dos" and "win_vxd".
V    = ../reference/vmdisp9x
B    = build
MCC  = i686-w64-mingw32-gcc
HOST = gcc
FIXLINK = $(B)/fixlink$(if $(filter Windows_NT,$(OS)),.exe)

INC16 = -I. -Idrv -I$(V) -I$(V)/ddk -I$(WATCOM)/h/win -I$(WATCOM)/h
C16   = wcc -q -wx -s -zu -zls -5 -ox -zW -wcd=303 $(INC16)
C32   = wcc386 -q -wx -s -zls -mf -DVXD32 -ei -oeatxhn -4s -d0 -wcd=303 -I. -I$(V) -I$(V)/ddk -I$(V)/vmware -I$(WATCOM)/h/win -I$(WATCOM)/h
CDLL  = -O2 -march=pentium -mtune=pentium-mmx -std=gnu11 -Wall -Wextra -Wno-unused-parameter -ffreestanding

DRV = enable init modes scrsw dibcall palette control dddrv rt16 accel pointer bitmaps
OBJ = $(DRV:%=$(B)/%.obj) $(B)/u4d.obj $(B)/dibwait.obj $(B)/glyphs.obj $(B)/dibthunk.obj $(B)/sswhook.obj

all: $(B)/atim1.drv $(B)/atim1.vxd $(B)/atim1dd.dll $(B)/atim1gl.dll $(B)/atim1.inf

$(B)/%.obj: drv/%.c m1info.h drv/m1drv.h | $(B)
	$(C16) -fo=$@ $<
$(B)/u4d.obj $(B)/dibwait.obj $(B)/glyphs.obj: $(B)/%.obj: drv/%.asm | $(B)
	wasm -q -fo=$@ $<
# without the jumps for what drv/ has itself
$(B)/dibthunk.asm: $(V)/dibthunk.asm Makefile | $(B)
	sed -E '/^DIB(FWD|THK)\s+(BitBlt|Output|RealizeObject|DibBlt|Pixel|Strblt|ScanLR|FastBorder|DibToDevice|StretchBlt|StretchDIBits|BitmapBits)\b/d' $< > $@
$(B)/dibthunk.obj: $(B)/dibthunk.asm
	wasm -q -fo=$@ $<
$(B)/%.obj: $(V)/%.asm | $(B)
	wasm -q -fo=$@ $<
$(B)/%.bin: $(V)/res/%.c | $(B)
	wcc -q -fo=$(B)/r_$*.obj $(INC16) $<
	wlink op quiet disable 1014, 1023 name $@ sys dos output raw file $(B)/r_$*.obj
$(B)/atim1.res: drv/atim1.rc $(B)/config.bin $(B)/colortab.bin $(B)/fonts.bin $(B)/fonts120.bin
	wrc -q -r -ad -bt=windows -fo=$@ -I$(B) -I$(WATCOM)/h/win -I$(WATCOM)/h $<
$(B)/dibeng.lib: $(V)/ddk/dibeng.lbc | $(B)
	wlib -b -q -n -fo -ii @$< $@
$(FIXLINK): $(V)/fixlink/fixlink.c | $(B)
	$(HOST) -w -o $@ $<
$(B)/atim1.drv: $(OBJ) $(B)/dibeng.lib $(B)/atim1.res $(FIXLINK) drv/atim1.lnk
	cd $(B) && wlink op quiet, start=DriverInit_ disable 2055 @../drv/atim1.lnk
	wrc -q $(B)/atim1.res $@
	$(FIXLINK) -40 $@

$(B)/atim1vxd.obj: vxd/atim1vxd.c vxd/dosports.h m1info.h | $(B)
	$(C32) -fo=$@ $<
$(B)/vxd_lib.obj: $(V)/vxd_lib.c | $(B)
	$(C32) -fo=$@ $<
$(B)/atim1.vxd: $(B)/atim1vxd.obj $(B)/vxd_lib.obj $(FIXLINK) vxd/atim1vxd.lnk
	cd $(B) && wlink op quiet @../vxd/atim1vxd.lnk
	$(FIXLINK) -vxd32 $@

$(B)/atim1dd.dll: hal/atim1dd.c hal/atim1bm.c hal/atim1d3d.c hal/atim1ov.c hal/m1hal.h hal/m1pal.h hal/atim1dd.def hal/ddraw.def m1glhal.h m1info.h $(FIXLINK)
	i686-w64-mingw32-dlltool -k -d hal/ddraw.def -l $(B)/libheap.a
	$(MCC) $(CDLL) -I. -s -shared -nostdlib -o $@ hal/atim1dd.c hal/atim1bm.c hal/atim1d3d.c hal/atim1ov.c hal/atim1dd.def $(B)/libheap.a -lkernel32 -lgcc \
	  -Wl,-e,_DllMain@12,--image-base,0xB0060000,--disable-dynamicbase,--disable-nxcompat,--subsystem,windows:4.0
	$(FIXLINK) -shared $@

GLC = $(addprefix gl/,main.c state.c vertex.c tex.c pixels.c list.c eval.c chip.c)
$(B)/atim1gl.dll: $(GLC) $(wildcard gl/*.h) gl/atim1gl.def gl/kernel32.def m1glhal.h | $(B)
	i686-w64-mingw32-dlltool -k -d gl/kernel32.def -l $(B)/liblock.a
	$(MCC) $(CDLL) -Wno-cast-function-type -ffast-math -s -shared -nostdlib -o $@ $(GLC) gl/atim1gl.def $(B)/liblock.a \
	  -lkernel32 -luser32 -lgdi32 -lddraw -lgcc \
	  -Wl,-e,_DllMain@12,--image-base,0x69D00000,--disable-dynamicbase,--disable-nxcompat,--subsystem,windows:4.0

$(B)/atim1.inf: atim1.inf | $(B)
	sed 's/$$/\r/' $< > $@
$(B):
	mkdir -p $@
check-palettes: ../ci/paltest.c hal/m1pal.h | $(B)
	$(HOST) -std=c11 -Wall -Wextra -Werror -O2 -o $(B)/paltest $<
	$(B)/paltest
clean:
	rm -rf $(B)
.PHONY: all clean check-palettes
