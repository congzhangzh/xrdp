AM_CPPFLAGS = \
  -I$(top_builddir) \
  -I$(top_srcdir)/wlup \
  -I$(top_srcdir)/common

if XRDP_WLUP_MUTTER
AM_CPPFLAGS += -DXRDP_WLUP_MUTTER
endif
if XRDP_WLUP_KWIN
AM_CPPFLAGS += -DXRDP_WLUP_KWIN
endif

LOG_DRIVER = env AM_TAP_AWK='$(AWK)' $(SHELL) \
                  $(top_srcdir)/tap-driver.sh

PACKAGE_STRING="wlup module"

TESTS = test_wlup
check_PROGRAMS = test_wlup

# The module core as built for libwlup, with a mock backend instead of
# the real ones
test_wlup_SOURCES = \
    test_wlup.h \
    test_wlup_main.c \
    test_wlup_core.c \
    test_wlup_gfx.c \
    test_wlup_clip.c \
    mock_backend.c

test_wlup_CFLAGS = \
    @CHECK_CFLAGS@

test_wlup_LDADD = \
    $(top_builddir)/wlup/wlup.lo \
    $(top_builddir)/wlup/wlup_gfx.lo \
    $(top_builddir)/wlup/wlup_clip.lo \
    $(top_builddir)/common/libcommon.la \
    @CHECK_LIBS@

# The test includes capture.c with a local buffer queue. It needs the
# PipeWire headers and library but never connects to a server.
if XRDP_WLUP_KWIN
test_wlup_SOURCES += test_wlup_pipewire.c
test_wlup_CFLAGS += $(WLUP_KWIN_CFLAGS)
test_wlup_LDADD += $(WLUP_KWIN_LIBS)
else
if XRDP_WLUP_MUTTER
test_wlup_SOURCES += test_wlup_pipewire.c
test_wlup_CFLAGS += $(WLUP_MUTTER_CFLAGS)
test_wlup_LDADD += $(WLUP_MUTTER_LIBS)
endif
endif
