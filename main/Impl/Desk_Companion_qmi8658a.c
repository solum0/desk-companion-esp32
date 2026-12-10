/* QMI8658A 板级接口：复用 I2C0 管理器，仅检查地址应答。 */
#include "Desk_Companion_qmi8658a.h"

#include "Desk_Companion_board_pins.h"
#include "Desk_Companion_core_i2c.h"

desk_companion_status_t qmi8658a_probe(void)
{
    static const core_i2c_device_t device = {
        .port = BOARD_I2C_PORT_NUM,
        .sda_pin = BOARD_I2C_SDA_GPIO,
        .scl_pin = BOARD_I2C_SCL_GPIO,
        .address = BOARD_QMI8658A_I2C_ADDRESS,
        .clock_hz = 100000,
    };
    return core_i2c_probe(&device);
}
