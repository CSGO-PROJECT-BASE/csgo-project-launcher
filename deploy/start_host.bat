@echo off
rem Starts the CS:GO Project host. Put this next to CsgoProjectHost.exe.
rem It listens on port 3100. Put a web server with HTTPS in front of it (see
rem Caddyfile) before players use it over the internet.
cd /d "%~dp0"
start "" "CsgoProjectHost.exe"
