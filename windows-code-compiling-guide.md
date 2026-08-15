# LeapPCX Compilation Guide for Windows
Revision 1, written by Brandon Tech Nerd, last updated 06/22/2026


## Overview

Follow the steps in this guide to start compiling LeapPCX for Windows. You will need:

*	**A computer or VM running Windows XP SP3 or later, with no other toolchains installed**. Maybe you can have multiple toolchains installed, but everytime I try to do that it always ends badly, so I only use 1 toolchain per computer or VM as a precaution. Also, I have never used Docker before, so I do not know how well that will work with an over 10-year-old toolchain.
*	[**The Qt 5.6.2 for Windows 32-bit, MinGW 4.9.2 installer**](https://web.archive.org/web/20161018152104/http://download.qt.io/official_releases/qt/5.6/5.6.2/qt-opensource-windows-x86-mingw492-5.6.2.exe) (1.01 GB) -  This is an offline installer (no Internet connection needed during installation) which contains everything needed for LeapPCX outside of CMake, including Qt 5.6.2 itself, Qt Creator (which will not work on XP and may not work on Vista either), and MinGW (GCC for Windows) 4.9.2.
*	[**The CMake 2.8.12.2 installer**](https://web.archive.org/web/20260525074000if_/https://cmake.org/files/v2.8/cmake-2.8.12.2-win32-x86.exe) (10.2 MB) -This will set up CMake, the build system used for LeapPCX.

## Installing Qt

First, run `qt-opensource-windows-x86-mingw492-5.6.2.exe`. Then, make sure to do the following during installation:

1. When you are asked to log in / sign up for a Qt Account, click the Skip button.
2. Either accept the default installation path of `C:\Qt\Qt5.6.2`, or use any path without spaces and substitute the default path for your chosen one throughout this guide.
3. If you are using Windows 7+ and want to use Qt Creator, you can enable  "Associate common file types with Qt Creator." I would just rather you use whatever IDE you are comfortable with, and also Qt Creator doesn’t even run on XP (and probably won't run on Vista either) (I do my dev work on a Dell E6530 running XP SP3, 7 SP1, and Mint XFCE so I can ensure XP compatibility with every build).
4. For now, I am just using the very lazy approach of sticking with the default components to select and install, as this should be far more than enough to get LeapPCX to compile and run. You can also install Qt Creator if you feel like using that.
5. Agree to the EULA and just use whatever Start Menu folder you would like, or just use the default one like I would. Now, Qt will start extracting the 3.63 GiB of toolchain onto your computer. This may take a few minutes, but afterwards Qt should be installed!

**After Qt installation is complete, your key paths should be** (and this is assuming you kept the default install directory of `C:\Qt\Qt5.6.2`, substitute if necessary):

| What	                  | Where                                |
| ----------------------- | ------------------------------------ |
| Qt DLLs and windeployqt | `C:\Qt\Qt5.6.2\5.6\mingw49_32\bin`   |
| MinGW 4.9.2 compiler	  | `C:\Qt\Qt5.6.2\Tools\mingw492_32\bin`|


**If you installed Qt to a different directory, you will have to modify build.bat**. See the section in bold labeled “If Qt was installed to a different directory” in “Compiling LeapPCX”.

## Installing CMake

Run `cmake-2.8.12.2-win32-x86.exe`.

**Make sure to select** `Add CMake to the system PATH for all users` **during installation.** This is the only permanent modification to PATH needed, as build.bat will automatically handle the Qt and MinGW paths.

Accept the default install directory (`C:\Program Files (x86)\CMake 2.8` for 64-bit systems, or `C:\Program Files\CMake 2.8` for 32-bit systems). Do whatever you want with the Start Menu folder, and wait for CMake installation to finish.

Open a new Command Prompt window and type `cmake –version` (without quotes) to test if CMake is working. If you see a response that looks something like `cmake version 2.8.12.2`, you are set! If you see a `not recognized` error, close the current command prompt window and open a new one (changes to environment variables require closing and reopening any Command Prompt windows.)

## Compiling LeapPCX

**Make sure the LeapPCX source** (contains build.bat, main.cpp, the core / frontend / resources folders etc) **is placed in any directory that doesn’t use spaces** (e.g. C:\projects\leappcx or C:\leappcx), as neither build.bat nor CMakeLists.txt made the grave mistake of hardcoding paths to my machine. build.bat will locate itself using %~dp0 no matter where or what you run it from.

**If Qt was installed to the default directory** (“C:\Qt\Qt5.6.2”), this should be everything you should need to do! Run build.bat and watch LeapPCX compile, and if the build succeeds, it will tell you to press any key to start LeapPCX!

**If Qt was installed to a different directory**: You will have to modify build.bat. Open it in any text editor which supports Unix line endings (like Notepad++), look for the line “set QT_ROOT=C:\Qt\Qt5.6.2”, and modify this to whichever directory Qt was installed to (should contain the 5.6, dist, Docs, Examples, Licenses, Tools, etc. folders). Save the changes and compilation should drum along all the way to the end.

**If something goes horrifically wrong**: submit a GitHub issue, contact me through Discord DMs, post/reply in the LFHacks server, or DM Reddit `u/fjfjgbjtjguf`, and I will try my best to assist you.
