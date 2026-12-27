dnl Some autoconf macros for AROS
dnl
dnl Search for a file, and place the result into the cache.

dnl AROS_REQUIRED(name,var)
dnl Checks if var is defined, and aborts otherwise. name is just for
dnl presentation to the user.
dnl
AC_DEFUN([AROS_REQUIRED],
[req_avail=yes
if test "$2" = ""; then
    req_avail=no
fi
if test "$2" = "no"; then
    req_avail=no
fi
if test "$req_avail" = "no"; then
    AC_MSG_ERROR([$1 is required to build AROS. Please install and run configure again.])
fi])

dnl AROS_CONFIG_WARNING(message)
dnl Records a non-fatal configuration warning describing an optional feature
dnl that will be missing from the build because a host component was not found.
dnl All recorded warnings are presented together at the end of the configure
dnl run. Each message is shown on its own line. Only call this for features
dnl that are actually used by the target currently being configured.
dnl
AC_DEFUN([AROS_CONFIG_WARNING],
[CONFIG_WARNINGS="${CONFIG_WARNINGS}  * $1
"])

dnl AROS_PROG(var,prog,args)
dnl Checks if prog is on the path. If it is, sets var to "prog args".
dnl args is optional.
dnl
AC_DEFUN([AROS_PROG],
[AC_CHECK_PROG([$1],[$2],[$2 $3])])

dnl AROS_PATH_PROG(var,prog,args)
dnl Like AROS_PROG but gets the full path
dnl
AC_DEFUN([AROS_PATH_PROG],
[AC_PATH_PROG([$1],[$2],[$2 $3])])

dnl AROS_HOST_CC_NAME
dnl Sets HOST_CC_NAME to the program name of the host C compiler. CC_BASE
dnl is a command, not a name: it may name the compiler with its directory
dnl and carry options, such as the -std=gnu23 that AC_PROG_CC appends since
dnl autoconf 2.72. The name is its first word that is not an option,
dnl without the directory. HOST_CC_NAME, a precious variable, overrides
dnl it for a compiler run through a wrapper such as ccache.
dnl
AC_DEFUN([AROS_HOST_CC_NAME],
[AC_ARG_VAR([HOST_CC_NAME],
    [program name of the host C compiler, from which the host LLVM tool
     names are derived (default: the first word of CC that is not an
     option, without its directory)])
if test -z "$HOST_CC_NAME"; then
    for aros_cc_word in $CC_BASE; do
        case "$aros_cc_word" in
            -*) continue ;;
        esac
        HOST_CC_NAME=`basename "$aros_cc_word"`
        break
    done
fi])

dnl AROS_BUILDCMD(var,prog,ext)
dnl appends the cmd part of prog with ext
dnl
AC_DEFUN([AROS_BUILDCMD],
[if test "$3" != ""; then
    if test "$2" != ""; then
        ac_prog_args=`expr "X$2" : '[[^ ]]* \(.*\)'`
        ac_prog_cmd=`expr "X$2" : '^\S*'`
        $1="$ac_prog_cmd[$]$3 $ac_prog_args"
    fi
fi])

dnl AROS_TOOL_CCPATH(var,prog,override)
dnl This will first look for the tool in the CC path and then in the
dnl normal path (CC path only supported for gcc at the moment)
AC_DEFUN([AROS_TOOL_CCPATH],
[
if test "$3" = ""; then
    ac_tool_[$2]=[$2]
else
    ac_tool_[$2]=[$3]
fi
if test "$GCC" = "yes"; then
    aros_gcc_[$2]=`$CC -print-prog-name=$ac_tool_[$2]`
    AC_PATH_PROG([$1], [`basename $aros_gcc_[$2]`], , [`dirname $aros_gcc_[$2]`])
fi
if test "$[$1]" = ""; then
    AC_PATH_PROGS([$1],[$ac_tool_[$2]])
fi
])

dnl AROS_TOOL_TARGET(var,prog,override)
dnl This is effectively the same as AROS_PROG, but adds the appropriate
dnl arch prefix when cross compiling. 
dnl
AC_DEFUN([AROS_TOOL_TARGET],
[
if test "$3" = ""; then
    if test "$cross_compiling" = "yes" ; then
        AC_PATH_PROG([$1],${target_tool_prefix}[$2])
    else
        AROS_TOOL_CCPATH($1, $2)
    fi
else
    ac_tool_optarg=`expr "X$3" : '[[^ ]]* \(.*\)'`
    AC_PATH_PROG($1, $3)
    $1="[$]$1 $ac_tool_optarg"
fi
])

dnl AROS_TOOL_KERNEL(var,prog,override)
dnl This is effectively the same as AROS_PROG, but adds the appropriate
dnl arch prefix when cross compiling. 
dnl
AC_DEFUN([AROS_TOOL_KERNEL],
[
if test "$3" = ""; then
    if test "$cross_compiling" = "yes" ; then
        AC_PATH_PROG([$1],${kernel_tool_prefix}[$2])
    else
        AROS_TOOL_CCPATH($1, $2)
    fi
else
    ac_tool_optarg=`expr "X$3" : '[[^ ]]* \(.*\)'`
    AC_PATH_PROG($1, $3)
    $1="[$]$1 $ac_tool_optarg"
fi
])

dnl AROS_CACHE_CHECK(message, var, check)
dnl This is similar to the AC_CACHE_CHECK macro, but it hides the
dnl prefix and stuff from the coders. We will get aros_$2 on the
dnl variable, and aros_cv_$2 on the cache variable.
AC_DEFUN([AROS_CACHE_CHECK],
[AC_MSG_CHECKING([$1])
AC_CACHE_VAL(aros_cv_[$2],
[$3
aros_cv_[$2]="[$]aros_[$2]"
])
aros_[$2]="[$]aros_cv_[$2]"
AC_MSG_RESULT([$]aros_$2)])

dnl AX_GCC_ARM_MARCH_CONFIG([BASEARCH], [SOFTVAR], [HARDVAR])
dnl BASEARCH: Base architecture (e.g. armv7-a)
dnl SOFTVAR:  Shell variable name to store the soft-float -march target
dnl HARDVAR:  Shell variable name to store the hard-float -march target

AC_DEFUN([AX_GCC_ARM_MARCH_CONFIG], [
  AC_REQUIRE([AC_PROG_CC])
  AC_REQUIRE([AC_PROG_GCC_TRADITIONAL])

  m4_pushdef([BASEARCH], [$1])
  m4_pushdef([SOFTVAR], [$2])
  m4_pushdef([HARDVAR], [$3])

  if test "$GCC_VERSION_MAJOR" -lt "10"; then
    if test "$GCC_VERSION_MAJOR" -lt "8"; then
      SOFTVAR="BASEARCH"
      HARDVAR="BASEARCH"
    else
      SOFTVAR="BASEARCH+nofp"
      HARDVAR="BASEARCH+fp"
    fi
    aros_config_cflags="$aros_config_cflags ${CFLAGS_NO_COMMON}"
  else
    SOFTVAR="BASEARCH+nofp"
    HARDVAR="BASEARCH+fp"
  fi

  AC_SUBST([SOFTVAR])
  AC_SUBST([HARDVAR])

  m4_popdef([BASEARCH])
  m4_popdef([SOFTVAR])
  m4_popdef([HARDVAR])
])