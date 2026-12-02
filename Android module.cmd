@echo off
rem Builds the game code for the Android version (TenchuZ-android-arm64.apk) from your disc.
rem The result is tenchu_game.so: copy it to your phone as the message at the end says.
"%~dp0TenchuZ.exe" --android-module %*
