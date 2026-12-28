#pragma once
#include <stdint.h>
/* One device on one of Qualcomm's I2C controllers. Each bus has one user, a thread of its own; there is no lock. */
struct i2c {
    uint32_t gsbi, controller; /* physical addresses */
    uint32_t number;           /* of the GSBI, for its clocks */
    uint32_t sda, scl;         /* pins */
    uint32_t address;          /* of the device */
    uintptr_t qup;             /* the rest is i2c.c's */
    uint32_t status;           /* the controller's last */
};
void i2c_start(struct i2c *bus);
/* 0, or in which step it failed */
int i2c_read(struct i2c *bus, uint32_t reg, uint8_t *to, uint32_t bytes);
int i2c_write(struct i2c *bus, uint32_t reg, uint32_t value);
