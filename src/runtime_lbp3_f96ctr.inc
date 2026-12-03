    /* lbp3: F96: Popit item state animation (age / 10.0): 67 ms at 150/s */
    {0x6c2943, 0}, {0x6c2c9d, 0}, {0x6c2cd4, 0}, {0x6c506f, 0}, {0x6c50cb, 0},
    /* label marquee: counter % [0x1062ed4] as a float phase */
    {0x697db0, 0}, {0x6d7712, 0},
    /* %31 alpha sawtooth */
    {0x1acc95, 0}, {0x1ad5b3, 0},
    /* %30 / 29.0: its siblings 0x2eb937, 0x2ebfc1 are on the mirror */
    {0x2ca169, 1},
    /* per-player draw: hold 30, fade 30 */
    {0x2ea8f0, 0}, {0x2ea6cb, 0},
    /* age / -33 + 1 fade */
    {0x431409, 0}, {0x4310f5, 0}, {0x4313f7, 0},
    /* age >= 30 idle test */
    {0x48e349, 0}, {0x48e325, 0}, {0x48f8ef, 0},
    /* age < 2 with the stamp set once per pass (0x269b6b): a 30 Hz alternation at N >= 3 */
    {0x495b1a, 0}, {0x495b9c, 0}, {0x496319, 0},
    /* & 0xf phase */
    {0x9525c9, 0},
    /* each its own stamp: repeat every 13, throttle against [0x1062b48] */
    {0x6b57b1, 0}, {0x4be088, 0},
    /* age <= 2 "used recently" (stamps 0x277e34, 0x277e50) and age >= 2 keep-alive (stamps 0x3db407, 0x3db87c): as at 60 */
    {0x277f40, 0}, {0x277e34, 0}, {0x277e50, 0}, {0x3dbb7a, 0}, {0x3db407, 0}, {0x3db87c, 0},
    /* prompt stamps (stamp = counter + 3 above the counter): the F94 fold covered only 0x519380; the logic's 0x519130 and the setters saw expired stamps at N >= 3, and the
     * setters' hold was lost between passes at N >= 4. At the 60 pace as at 60 fixed */
    {0x5191b2, 0}, {0x5192d9, 0}, {0x51955c, 0}, {0x51a110, 0}, {0x51a2e0, 0}, {0xbeca22, 0}, {0xbecb6e, 0}, {0xbeccb8, 0}, {0xbeced7, 0},
