/* Register access for the host test: every read and write goes to the simulated chip in rge_test.cpp. */
#ifndef RGE_FAKECHIP_H
#define RGE_FAKECHIP_H
uint32_t	fake_read(uint32_t reg, int size);
void		fake_write(uint32_t reg, uint32_t val, int size);
#define RGE_WRITE_4(sc, reg, val) ((void)(sc), fake_write((reg), (uint32_t)(val), 4))
#define RGE_WRITE_2(sc, reg, val) ((void)(sc), fake_write((reg), (uint16_t)(val), 2))
#define RGE_WRITE_1(sc, reg, val) ((void)(sc), fake_write((reg), (uint8_t)(val), 1))
#define RGE_READ_4(sc, reg)	((void)(sc), fake_read((reg), 4))
#define RGE_READ_2(sc, reg)	((void)(sc), (uint16_t)fake_read((reg), 2))
#define RGE_READ_1(sc, reg)	((void)(sc), (uint8_t)fake_read((reg), 1))
#endif
