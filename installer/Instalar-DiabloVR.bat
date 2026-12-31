@echo off
rem Diablo VR for Meta Quest: double-click to install. / Duplo clique para instalar.
title Diablo VR
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0instalador.ps1" %*
