@echo off
rem Yonetici olarak calistirin. config.json'daki portu degistirdiyseniz asagidaki PORT degerini de guncelleyin.
set PORT=8080
netsh advfirewall firewall delete rule name="KO Manager Web" >nul 2>nul
netsh advfirewall firewall add rule name="KO Manager Web" dir=in action=allow protocol=TCP localport=%PORT%
pause
