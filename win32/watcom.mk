# Open Watcom build of the Windows programs (32-bit).
# From the repository root, after C:\Watcom\owsetenv.bat:
#   wmake -f win32\watcom.mk
#
# Output: build\watcom\tn5250.exe, telnet5250.exe, lp5250d.exe, dftmap.exe

ow = build\watcom
obj = $(ow)\obj
cc = wcc386
cflags = -bt=nt -zq -j -bm -za99 -I=$(ow) -I=lib5250
wincflags = $(cflags) -I=win32
# dftmap includes shlobj.h. This Watcom's Vista shobjidl.h does not parse,
# and dftmap only needs the XP shell interfaces.
dftflags = $(wincflags) -dWINVER=0x0501 -d_WIN32_WINNT=0x0501 -dNTDDI_VERSION=0x05010200

libs = ws2_32.lib,secur32.lib,crypt32.lib,ncrypt.lib,winmm.lib
guilibs = $(libs),user32.lib,gdi32.lib,advapi32.lib

libobjs = &
    $(obj)\buffer.obj &
    $(obj)\conf.obj &
    $(obj)\dbuffer.obj &
    $(obj)\debug.obj &
    $(obj)\display.obj &
    $(obj)\field.obj &
    $(obj)\macro.obj &
    $(obj)\menu.obj &
    $(obj)\printsession.obj &
    $(obj)\record.obj &
    $(obj)\scrollbar.obj &
    $(obj)\scs.obj &
    $(obj)\session.obj &
    $(obj)\sslstream.obj &
    $(obj)\stream.obj &
    $(obj)\telnetstr.obj &
    $(obj)\terminal.obj &
    $(obj)\utility.obj &
    $(obj)\version.obj &
    $(obj)\window.obj &
    $(obj)\wtd.obj &
    $(obj)\schannel.obj

all : $(ow)\tn5250.exe $(ow)\telnet5250.exe $(ow)\lp5250d.exe $(ow)\dftmap.exe .SYMBOLIC
    @echo Open Watcom programs are in build\watcom

.BEFORE
    @if not exist $(ow) mkdir $(ow)
    @if not exist $(obj) mkdir $(obj)

$(ow)\config.h : win32\owconfig.h
    @copy /y win32\owconfig.h $(ow)\config.h >nul

$(obj)\buffer.obj : lib5250\buffer.c $(ow)\config.h
    $(cc) $(cflags) -fr=$(obj)\buffer.err -fo=$(obj)\buffer.obj lib5250\buffer.c
$(obj)\conf.obj : lib5250\conf.c $(ow)\config.h
    $(cc) $(cflags) -fr=$(obj)\conf.err -fo=$(obj)\conf.obj lib5250\conf.c
$(obj)\dbuffer.obj : lib5250\dbuffer.c $(ow)\config.h
    $(cc) $(cflags) -fr=$(obj)\dbuffer.err -fo=$(obj)\dbuffer.obj lib5250\dbuffer.c
$(obj)\debug.obj : lib5250\debug.c $(ow)\config.h
    $(cc) $(cflags) -fr=$(obj)\debug.err -fo=$(obj)\debug.obj lib5250\debug.c
$(obj)\display.obj : lib5250\display.c $(ow)\config.h
    $(cc) $(cflags) -fr=$(obj)\display.err -fo=$(obj)\display.obj lib5250\display.c
$(obj)\field.obj : lib5250\field.c $(ow)\config.h
    $(cc) $(cflags) -fr=$(obj)\field.err -fo=$(obj)\field.obj lib5250\field.c
$(obj)\macro.obj : lib5250\macro.c $(ow)\config.h
    $(cc) $(cflags) -fr=$(obj)\macro.err -fo=$(obj)\macro.obj lib5250\macro.c
$(obj)\menu.obj : lib5250\menu.c $(ow)\config.h
    $(cc) $(cflags) -fr=$(obj)\menu.err -fo=$(obj)\menu.obj lib5250\menu.c
$(obj)\printsession.obj : lib5250\printsession.c $(ow)\config.h
    $(cc) $(cflags) -fr=$(obj)\printsession.err -fo=$(obj)\printsession.obj lib5250\printsession.c
$(obj)\record.obj : lib5250\record.c $(ow)\config.h
    $(cc) $(cflags) -fr=$(obj)\record.err -fo=$(obj)\record.obj lib5250\record.c
$(obj)\scrollbar.obj : lib5250\scrollbar.c $(ow)\config.h
    $(cc) $(cflags) -fr=$(obj)\scrollbar.err -fo=$(obj)\scrollbar.obj lib5250\scrollbar.c
$(obj)\scs.obj : lib5250\scs.c $(ow)\config.h
    $(cc) $(cflags) -fr=$(obj)\scs.err -fo=$(obj)\scs.obj lib5250\scs.c
$(obj)\session.obj : lib5250\session.c $(ow)\config.h
    $(cc) $(cflags) -fr=$(obj)\session.err -fo=$(obj)\session.obj lib5250\session.c
$(obj)\sslstream.obj : lib5250\sslstream.c $(ow)\config.h
    $(cc) $(cflags) -fr=$(obj)\sslstream.err -fo=$(obj)\sslstream.obj lib5250\sslstream.c
$(obj)\stream.obj : lib5250\stream.c $(ow)\config.h
    $(cc) $(cflags) -fr=$(obj)\stream.err -fo=$(obj)\stream.obj lib5250\stream.c
$(obj)\telnetstr.obj : lib5250\telnetstr.c $(ow)\config.h
    $(cc) $(cflags) -fr=$(obj)\telnetstr.err -fo=$(obj)\telnetstr.obj lib5250\telnetstr.c
$(obj)\terminal.obj : lib5250\terminal.c $(ow)\config.h
    $(cc) $(cflags) -fr=$(obj)\terminal.err -fo=$(obj)\terminal.obj lib5250\terminal.c
$(obj)\utility.obj : lib5250\utility.c $(ow)\config.h
    $(cc) $(cflags) -fr=$(obj)\utility.err -fo=$(obj)\utility.obj lib5250\utility.c
$(obj)\version.obj : lib5250\version.c $(ow)\config.h
    $(cc) $(cflags) -fr=$(obj)\version.err -fo=$(obj)\version.obj lib5250\version.c
$(obj)\window.obj : lib5250\window.c $(ow)\config.h
    $(cc) $(cflags) -fr=$(obj)\window.err -fo=$(obj)\window.obj lib5250\window.c
$(obj)\wtd.obj : lib5250\wtd.c $(ow)\config.h
    $(cc) $(cflags) -fr=$(obj)\wtd.err -fo=$(obj)\wtd.obj lib5250\wtd.c
$(obj)\schannel.obj : lib5250\schannel.c $(ow)\config.h
    $(cc) $(cflags) -fr=$(obj)\schannel.err -fo=$(obj)\schannel.obj lib5250\schannel.c

$(obj)\tn5250-win.obj : win32\tn5250-win.c $(ow)\config.h
    $(cc) $(wincflags) -fr=$(obj)\tn5250-win.err -fo=$(obj)\tn5250-win.obj win32\tn5250-win.c
$(obj)\winterm.obj : win32\winterm.c $(ow)\config.h
    $(cc) $(wincflags) -fr=$(obj)\winterm.err -fo=$(obj)\winterm.obj win32\winterm.c
$(obj)\lp5250d-win.obj : win32\lp5250d-win.c $(ow)\config.h
    $(cc) $(wincflags) -fr=$(obj)\lp5250d-win.err -fo=$(obj)\lp5250d-win.obj win32\lp5250d-win.c
$(obj)\telnet5250.obj : win32\telnet5250.c $(ow)\config.h
    $(cc) $(wincflags) -fr=$(obj)\telnet5250.err -fo=$(obj)\telnet5250.obj win32\telnet5250.c
$(obj)\conterm.obj : win32\conterm.c $(ow)\config.h
    $(cc) $(wincflags) -fr=$(obj)\conterm.err -fo=$(obj)\conterm.obj win32\conterm.c
$(obj)\dftmap.obj : win32\dftmap.c $(ow)\config.h
    $(cc) $(dftflags) -fr=$(obj)\dftmap.err -fo=$(obj)\dftmap.obj win32\dftmap.c

$(ow)\5250.lib : $(libobjs)
    cd $(ow) & if exist 5250.lib del 5250.lib
    cd $(ow) & wlib -q -n -b 5250.lib +obj\buffer.obj +obj\conf.obj +obj\dbuffer.obj +obj\debug.obj +obj\display.obj +obj\field.obj +obj\macro.obj +obj\menu.obj +obj\printsession.obj +obj\record.obj +obj\scrollbar.obj +obj\scs.obj +obj\session.obj +obj\sslstream.obj +obj\stream.obj +obj\telnetstr.obj +obj\terminal.obj +obj\utility.obj +obj\version.obj +obj\window.obj +obj\wtd.obj +obj\schannel.obj

$(ow)\tn5250.res : win32\tn5250-res.rc win32\resource.h win32\tn5250.ico
    cd win32 & wrc -q -r -bt=nt -I$(%WATCOM)\h\nt -fo=..\$(ow)\tn5250.res tn5250-res.rc

$(ow)\telnet5250.lnk : win32\watcom.mk
    @%create $@
    @%append $@ system nt
    @%append $@ name telnet5250.exe
    @%append $@ option quiet
    @%append $@ option stack=1048576
    @%append $@ file obj\telnet5250.obj,obj\conterm.obj
    @%append $@ library 5250.lib
    @%append $@ library $(guilibs)

$(ow)\tn5250.lnk : win32\watcom.mk
    @%create $@
    @%append $@ system nt_win
    @%append $@ name tn5250.exe
    @%append $@ option quiet
    @%append $@ option stack=1048576
    @%append $@ option resource=tn5250.res
    @%append $@ file obj\tn5250-win.obj,obj\winterm.obj
    @%append $@ library 5250.lib
    @%append $@ library $(guilibs),comdlg32.lib

$(ow)\lp5250d.lnk : win32\watcom.mk
    @%create $@
    @%append $@ system nt_win
    @%append $@ name lp5250d.exe
    @%append $@ option quiet
    @%append $@ option stack=1048576
    @%append $@ file obj\lp5250d-win.obj
    @%append $@ library 5250.lib
    @%append $@ library $(guilibs),comdlg32.lib,winspool.lib,shell32.lib

$(ow)\dftmap.lnk : win32\watcom.mk
    @%create $@
    @%append $@ system nt_win
    @%append $@ name dftmap.exe
    @%append $@ option quiet
    @%append $@ option stack=1048576
    @%append $@ file obj\dftmap.obj
    @%append $@ library 5250.lib
    @%append $@ library $(guilibs),shell32.lib,ole32.lib,uuid.lib

$(ow)\telnet5250.exe : $(obj)\telnet5250.obj $(obj)\conterm.obj $(ow)\5250.lib $(ow)\telnet5250.lnk
    cd $(ow) & wlink @telnet5250.lnk

$(ow)\tn5250.exe : $(obj)\tn5250-win.obj $(obj)\winterm.obj $(ow)\5250.lib $(ow)\tn5250.res $(ow)\tn5250.lnk
    cd $(ow) & wlink @tn5250.lnk

$(ow)\lp5250d.exe : $(obj)\lp5250d-win.obj $(ow)\5250.lib $(ow)\lp5250d.lnk
    cd $(ow) & wlink @lp5250d.lnk

$(ow)\dftmap.exe : $(obj)\dftmap.obj $(ow)\5250.lib $(ow)\dftmap.lnk
    cd $(ow) & wlink @dftmap.lnk

clean : .SYMBOLIC
    -rmdir /s /q $(ow)
