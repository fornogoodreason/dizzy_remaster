@echo off
rem Fantastic Dizzy (native PC build): start file. Double-click, or drop a ROM on it.
cd /d "%~dp0"
set "ROM=%~1"
if "%ROM%"=="" for %%F in (*.bin *.md *.gen) do if %%~zF==524288 set "ROM=%%F"
rem No ROM: the program opens a file picker.
if exist settings.ini goto have_settings
>settings.ini echo [video]
>>settings.ini echo fullscreen = 1
>>settings.ini echo window_size = 1920x1080
:have_settings
if exist enhancements.ini goto have_enh
>enhancements.ini echo [enhancements]
>>enhancements.ini echo start_menu = 1
>>enhancements.ini echo coop = 1
>>enhancements.ini echo lives = 2
>>enhancements.ini echo run_button = 1
>>enhancements.ini echo randomizer = 0
>>enhancements.ini echo seed = 0
:have_enh
if "%ROM%"=="" (start "" FantasticDizzy.exe) else (start "" FantasticDizzy.exe "%ROM%")
