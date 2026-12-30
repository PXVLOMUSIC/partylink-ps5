# RNNoise

PartyLink builds the inference sources and built-in weights from [Xiph RNNoise v0.1.1](https://github.com/xiph/rnnoise/tree/v0.1.1). See COPYING and AUTHORS. The source archive SHA-256 is 1641712c9ae31f3b364e8b2f2e0ec3ce24330e76055c151f695941b0ea5d3987.

The C files and their headers are kept together for both builds. Training tools and the external weight reader are omitted. Local changes check allocation, warm up FFT tables, reset state without allocation and replace intentional null writes in invalid activation branches with explicit traps.
