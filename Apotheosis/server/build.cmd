@echo off
rem 单文件服务端构建（Windows / Go 1.23+ / 零第三方依赖）
setlocal
set GO=%~dp0..\..\..\tool\go\bin\go.exe
if not exist "%GO%" set GO=go
set GOPATH=%~dp0..\..\..\tool\gopath
set GOCACHE=%~dp0..\..\..\tool\gocache
pushd "%~dp0"
if not exist dist mkdir dist
"%GO%" build -trimpath -ldflags "-s -w" -o dist\server.exe .
if errorlevel 1 (
  echo build failed
  popd
  exit /b 1
)
echo built dist\server.exe
popd
