@echo off
@setlocal EnableExtensions DisableDelayedExpansion || exit /b -1

for %%I in (%0) do set "progname=%%~nI"

if not defined git (set "git=git")
if not defined gitdir (set "gitdir=.")
set "head=HEAD"
set "width=10"
set "date_type=cd"
set "limit=20"
set "prefix=RUBY"
goto :optloop

:usage
    for %%I in (
        "usage: %progname% [options] [working-directory [head]]"
        "options:"
        "  -g, --git=git-command         specify the git command (%git%)"
        "  -d, --date=author|committer   specify date type (committer)"
        "  -w, --width=width             abbreviation width (%width%)"
        "  -l, --limit=NUM               limit branch name length (%limit%)"
        "  -p, --prefix=PREFIX           use PREFIX as the symbol prefix (%prefix%)"
    ) do echo.%%~I
    exit %1
:die
    for %%I in (%1) do (echo %progname%: %%~I) 1>&2
    call :usage 1 1>&2

:optloop
set "opt=%~1"
if not defined opt (goto :optend)
if not "%opt:~0,1%" == "-" (goto :optend)
if "%opt%" == "--" (shift /1 & goto :optend)
    shift
    if not "%opt:~0,2%" == "--" goto :shortopt
        for /f "delims== tokens=1,*" %%I in ("%opt%") do (set "opt=%%I" & set "optarg=%%J")
    goto :eachopt
    :shortopt
        set "optarg=%opt:~2%"
        set "opt=%opt:~0,2%"
        if defined optarg goto :have_optarg
            set "optarg=%1"
            if not defined optarg (
                call :die "Missing argument for %opt%"
            )
            set "optarg=%~1"
            if "%optarg:~0,1%" == "-" (set optarg=) else (shift)
        :have_optarg
            if "%opt%" == "-g" (set "opt=--git" & goto :eachopt)
            if "%opt%" == "-d" (set "opt=--date" & goto :eachopt)
            if "%opt%" == "-w" (set "opt=--width" & goto :eachopt)
            if "%opt%" == "-l" (set "opt=--limit" & goto :eachopt)
            if "%opt%" == "-p" (set "opt=--prefix" & goto :eachopt)
            if "%opt%" == "-h" (set "opt=--help" & goto :eachopt)
            call :die "Unknown option %opt"
        ::-
    :eachopt
    if defined optarg (for %%I in ("%optarg%") do (set "optarg=%%~I") & goto :havearg)
        set "optarg=%1"
        if "%optarg:~0,1%" == "-" (set "optarg=") else (shift)
    :havearg
    if "%opt%" == "--git" (
        set "git=%optarg%"
        goto :optloop
    )
    if "%opt%" == "--date" (
        ((echo author) | findstr -b -l -c:"%optarg%" > nul) && (set "date_type=ad" & goto :optloop)
        ((echo committer) | findstr -b -l -c:"%optarg%" > nul) && (set "date_type=cd" & goto :optloop)
        call :die "Unknown date %optarg%"
    )
    if "%opt%" == "--width" (
        set /a "width=%optarg%"
        goto :optloop
    )
    if "%opt%" == "--limit" (
        set /a "limit=%optarg%"
        goto :optloop
    )
    if "%opt%" == "--prefix" (
        set "prefix=%optarg%"
        goto :optloop
    )
    if "%opt%" == "--debug" (
        set "PROMPT=$E[94m+$E[m$S"
        echo on
        goto :optloop
    )
    if "%opt%" == "--help" (
        call :usage
    )
    call :die "Unknown option: %1"

:optend

if not defined git goto :EOF

if not "%1" == "" (set "gitdir=%~1")
if not "%2" == "" (set "head=%~2")

set TZ=UTC

(for /f "usebackq tokens=1" %%I in (
    `%git% -C "%gitdir%" symbolic-ref --short %head%`
) do set branch=%%I) 2> nul
if not defined branch (
   set "branch=%head%"
)
(for /f "usebackq" %%I in (
    `%git% -C "%gitdir%" log -1 --no-show-signature "--format=%%<(%limit%,trunc)%%S" "%branch%"`
) do set branch=%%I) 2> nul
if not defined branch (
   set "branch=%head%"
)

(for /f "usebackq tokens=*" %%I in (
    `%git% -C "%gitdir%" log -1 --no-show-signature "--format=%%s" "%head%@{upstream}..%head%"`
) do set "title=%%I") 2> nul
if defined title (set title=%title:"=\"%)

(for /f "usebackq tokens=1-6" %%A in (
    `%git% -C "%gitdir%" log -1 --no-show-signature "--abbrev=%width%" ^
     "--date=format-local:%%FT%%TZ %%Y %%m %%d" "--format=%%h %%H %%%date_type%" "%head%" --`
) do (
    set rev=%%A
    set full=%%B
    set dt=%%C
    set yy=%%D
    set /a mm=1%%E %% 100
    set /a dd=1%%F %% 100
)) 2> nul

if "%rev%" == "" goto :EOF

echo #define %prefix%_REVISION "%rev%"
echo #define %prefix%_FULL_REVISION "%full%"
echo #define %prefix%_BRANCH_NAME "%branch%"
if defined title echo #define %prefix%_LAST_COMMIT_TITLE "%title%\n"
echo #define %prefix%_RELEASE_DATETIME "%dt%"
echo #define %prefix%_RELEASE_YEAR %yy%
echo #define %prefix%_RELEASE_MONTH %mm%
echo #define %prefix%_RELEASE_DAY %dd%

@endlocal
