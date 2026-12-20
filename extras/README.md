# Standalone sketches (not built by PlatformIO in this project)

- `kcan_logger/main.cpp` – K-CAN logger used in the car: candump output at 921600 baud,
  keyboard markers, status lines. To use it, copy it into `src/main.cpp` of a separate
  PlatformIO project (monitor_speed = 921600, monitor_filters = log2file).
- `kcan_test/kcan_test.ino` – bench self-test (`s`, transmits! never on the car's bus),
  listen mode table (`l`), sleep (`x`). 115200 baud. Note: in `enterListen()` the transceiver
  must be put in normal mode (`setTransceiver(HIGH, HIGH)`) to receive in the car.
