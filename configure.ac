#                                               -*- Autoconf -*-
# Process this file with autoconf to produce a configure script.

AC_PREREQ([2.61])
AC_INIT([mochad-redux], m4_esyscmd_s([cat VERSION]), [https://github.com/Monsterray/mochad-redux/issues])
AC_CONFIG_SRCDIR([src/core/mochad.c])
AM_INIT_AUTOMAKE([foreign -Wall -Werror subdir-objects])

# Checks for programs.
AC_PROG_CC
AC_PROG_INSTALL
AC_PROG_MAKE_SET

# Checks for libraries.
AC_SEARCH_LIBS([libusb_init],[usb-1.0])
AC_SEARCH_LIBS([clock_gettime],[rt])

# Checks for header files.
AC_CHECK_HEADERS([fcntl.h netdb.h netinet/in.h stdlib.h string.h sys/socket.h syslog.h unistd.h])

# Checks for typedefs, structures, and compiler characteristics.
AC_TYPE_PID_T
AC_TYPE_SIZE_T
AC_TYPE_UINT16_T
AC_TYPE_UINT8_T

# Checks for library functions.
AC_FUNC_FORK
AC_FUNC_MALLOC
AC_CHECK_FUNCS([alarm getaddrinfo gai_strerror memset select socket strerror strtol strtoul])

# Build hardening. Each flag is probed with a test link and used only when the
# compiler and linker accept it, so unsupported toolchains still build.
AC_ARG_ENABLE([hardening],
  [AS_HELP_STRING([--disable-hardening],
    [do not add compiler and linker hardening flags (default: enabled when supported)])],
  [], [enable_hardening=yes])
HARDEN_CPPFLAGS=
HARDEN_CFLAGS=
HARDEN_LDFLAGS=
AS_IF([test "x$enable_hardening" != xno], [
  mochad_save_CFLAGS=$CFLAGS
  mochad_save_LDFLAGS=$LDFLAGS

  # _FORTIFY_SOURCE needs optimization; skip it for -O0 builds.
  AS_CASE([" $CFLAGS "], [*" -O0 "*], [], [
    AC_MSG_CHECKING([whether the compiler accepts -D_FORTIFY_SOURCE=2])
    CFLAGS="$mochad_save_CFLAGS -O2 -Werror -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=2"
    AC_LINK_IFELSE([AC_LANG_PROGRAM([[#include <string.h>]], [[char b[8]; memset(b, 0, sizeof b); return b[0];]])],
      [AC_MSG_RESULT([yes]); HARDEN_CPPFLAGS="-U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=2"],
      [AC_MSG_RESULT([no])])
  ])

  AC_MSG_CHECKING([whether the compiler accepts -fstack-protector-strong])
  CFLAGS="$mochad_save_CFLAGS -Werror -fstack-protector-strong"
  LDFLAGS="$mochad_save_LDFLAGS -fstack-protector-strong"
  AC_LINK_IFELSE([AC_LANG_PROGRAM()],
    [AC_MSG_RESULT([yes])
     HARDEN_CFLAGS="$HARDEN_CFLAGS -fstack-protector-strong"
     HARDEN_LDFLAGS="$HARDEN_LDFLAGS -fstack-protector-strong"],
    [AC_MSG_RESULT([no])])

  AC_MSG_CHECKING([whether the toolchain builds position-independent executables])
  CFLAGS="$mochad_save_CFLAGS -Werror -fPIE"
  LDFLAGS="$mochad_save_LDFLAGS -pie"
  AC_LINK_IFELSE([AC_LANG_PROGRAM()],
    [AC_MSG_RESULT([yes])
     HARDEN_CFLAGS="$HARDEN_CFLAGS -fPIE"
     HARDEN_LDFLAGS="$HARDEN_LDFLAGS -pie"],
    [AC_MSG_RESULT([no])])

  AC_MSG_CHECKING([whether the linker accepts -Wl,-z,relro,-z,now])
  CFLAGS="$mochad_save_CFLAGS"
  LDFLAGS="$mochad_save_LDFLAGS -Wl,-z,relro,-z,now"
  AC_LINK_IFELSE([AC_LANG_PROGRAM()],
    [AC_MSG_RESULT([yes]); HARDEN_LDFLAGS="$HARDEN_LDFLAGS -Wl,-z,relro,-z,now"],
    [AC_MSG_RESULT([no])])

  CFLAGS=$mochad_save_CFLAGS
  LDFLAGS=$mochad_save_LDFLAGS
])
AC_SUBST([HARDEN_CPPFLAGS])
AC_SUBST([HARDEN_CFLAGS])
AC_SUBST([HARDEN_LDFLAGS])

AC_CONFIG_FILES([Makefile scripts/mochad-redux-setup:scripts/setup/mochad-redux-setup.in])
AC_OUTPUT
