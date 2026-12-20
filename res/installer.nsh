; Copyright (C) 2026 Leigh Johnston
;
; Permission is hereby granted, free of charge, to any person obtaining a copy
; of this software and associated documentation files (the "Software"), to deal
; in the Software without restriction, including without limitation the rights
; to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
; copies of the Software, and to permit persons to whom the Software is
; furnished to do so, subject to the following conditions:
;
; The above copyright notice and this permission notice shall be included in all
; copies or substantial portions of the Software.
;
; THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
; IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
; FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
; AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
; LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
; OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
; SOFTWARE.

; Extra commands for the installer that CPack makes with NSIS. See the end of CMakeLists.txt.

!include LogicLib.nsh

; Windows won't replace or delete a program or DLL that's in use, and every program started with SelectCores has
; one of its DLLs loaded. Ask for them to be closed, rather than leave a mixture of old and new files, or bits behind.
; A silent install or uninstall gives up instead.
!macro SelectCoresWaitForFile FILE
    ${DoWhile} ${FileExists} "$INSTDIR\${FILE}"
        ClearErrors
        FileOpen $R9 "$INSTDIR\${FILE}" a
        ${IfNot} ${Errors}
            FileClose $R9
            ${ExitDo}
        ${EndIf}
        MessageBox MB_RETRYCANCEL|MB_ICONEXCLAMATION "SelectCores is in use.$\n$\nClose it, and any programs you started with it, then choose Retry." /SD IDCANCEL IDRETRY +3
        SetErrorLevel 2
        Abort "SelectCores is in use."
    ${Loop}
    ClearErrors
!macroend

!macro SelectCoresWaitUntilUnused
    !insertmacro SelectCoresWaitForFile SelectCores.exe
    !insertmacro SelectCoresWaitForFile SelectCores64.dll
    !insertmacro SelectCoresWaitForFile SelectCores32.dll
!macroend
