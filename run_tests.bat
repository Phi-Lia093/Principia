@echo off
rem Run the headless test suite on Windows (run from the repo root, where
rem config/ and data/ live).  The packed resources are not required.
setlocal
echo == test_hotkey ==
build\win\tests\test_hotkey.exe
echo == test_orbit ==
build\win\tests\test_orbit.exe
echo == test_spk (needs data\de440s.bsp) ==
build\win\tests\test_spk.exe
echo == test_apsides ==
build\win\tests\test_apsides.exe
echo == test_physics ==
build\win\tests\test_physics.exe
echo == test_save (needs data + config) ==
build\win\tests\test_save.exe
echo == test_real (needs data + config) ==
build\win\tests\test_real.exe
echo == test_challenge (needs config) ==
build\win\tests\test_challenge.exe
echo All tests done.
endlocal
