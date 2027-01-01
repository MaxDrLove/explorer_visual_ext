#include "harness.h"
#include "stream_bzip2.h"
#include "stream_card.h"
#include "stream_sniff.h"
#include "stream_zstd.h"
#include "tools.h"
#include <bit>
#include <numeric>
#include <set>
#include <thread>

// A CHECK that also says which row of a table failed.
#define CHECK_AT(condition, what) do { if (!(condition)) throw std::runtime_error( \
    std::format("{}:{}: {} [{}]", __FILE__, __LINE__, #condition, what)); } while (false)

// bzip2 and Zstandard previews. The compressed fixtures below were produced once, offline: libbz2 and the Python zstd
// binding for the ordinary files, a small independent bzip2 encoder for randomised blocks, several tables and several
// blocks. The payloads they decode to are rebuilt here byte for byte, so every test compares real content.
namespace {
using namespace tests;
using namespace eve;
using stream::BzipInfo;
using stream::BzipOutcome;
using stream::Content;
using stream::ZstdHeaderStatus;
using stream::ZstdInfo;
using stream::ZstdOutcome;

// text, 40 lines, level 9: 198 bytes
constexpr std::string_view bzText =
    "QlpoOTFBWSZTWQxf/skAAoBZgAAQQAB/8D////AwARkgNKj/1VA/9VTQBoaAABg00aaYTEyYCBpgUqVP1IDQGgDINM1HiJsE"
    "9RNBNomgmoTeJgTeJ5CdSa8JjCYwmB19nbmmc5zVQAqoAAAAAAAEAtAwatezbaqqqqqqqqqr1klSySVOkkqXpJTYJuCcRMif"
    "gnAJxE6BNQn0JgTcJqE0E1ifgnKJ7CbxOAmRNon6JxEyE0E0E8BV/Cfwn+LuSKcKEgGL/9kg";
// the same text, level 1: 198 bytes
constexpr std::string_view bzTextLevel1 =
    "QlpoMTFBWSZTWQxf/skAAoBZgAAQQAB/8D////AwARkgNKj/1VA/9VTQBoaAABg00aaYTEyYCBpgUqVP1IDQGgDINM1HiJsE"
    "9RNBNomgmoTeJgTeJ5CdSa8JjCYwmB19nbmmc5zVQAqoAAAAAAAEAtAwatezbaqqqqqqqqqr1klSySVOkkqXpJTYJuCcRMif"
    "gnAJxE6BNQn0JgTcJqE0E1ifgnKJ7CbxOAmRNon6JxEyE0E0E8BV/Cfwn+LuSKcKEgGL/9kg";
// xorshift noise, 1500 bytes: 1889 bytes
constexpr std::string_view bzBinary =
    "QlpoOTFBWSZTWVVZAuEAArR///////////////////////v/////////////////////0AP9e9e491u7123d63i3JPKDymmG"
    "p6RkA0HlNDTammnqemk0ek2oxPSaYjaENojJp5ENpPUG0jE9R6Rk9I2TUAeoeiepkaZpNBk2ppo0eo02pp4ImymnqaPFPJNp"
    "NqfpNT0hkxqJDTTGgDSB6MpjSYDSZMAmIYAjATAmepqbQNNAEGBBphp6hDCZMAaBpMaJ6aQGjT1NoGUwEwANIZNGTRmmmggk"
    "PUGjIZPUGjQ/VMm1P1EZGymR6mjaaNJ6mjNNJk/VNMEepgymZTNIZ6UZppHkjJkaPU9R6R6mQ9TNBqYJ6IGjTR6Jho1AbUA9"
    "Q02iNND8qGNR6QdJkwaAATA0EyMAmRgGgAAGQGmgE0aaMAABGAAamEw0mExM0NANCZPQAIzUwAEYAJgAARiDUz0ptRso0zap"
    "snopmiaaemSek9TEGhp6J6QxDTaYkejIJ6mjBMTT0gbUGnqNAAZPSMagNNHqYBHpHqZPQaaTE09NQ09RoGE9RoabT1TTQHpi"
    "jJA6LxIDTFaHqa4BuQLvtyA/6FpTUC6ql8XZJoP9b1+RHafPb8fvptliFrAkSADZIGpdK5rdJFwmwAJ+Ycw4MdCU/Pb0neqa"
    "9gFVXKahF+paNMkVDJVDPDyQBkWINyjo7iPWNgrCPMrVUkOzs5YoC0MHjdsp9Vx4r0DrtTtygFwfCiZ9Ha6NtqDIvcP/l2SP"
    "9hA/Erc9txqpCeGBjiBxH3wX0R2mnQVh1uhVSTvI+wmoG+qWqIbM9Jc2O47KGp027AANIcxL7Yv1Uz3Tepc3NfB8RsbeXro5"
    "LSEA4Su7DnZq/SOXnCPDJYawwWyePxURNXpVTchjLMZ5kmCmkasA3COgkL+/bWL4I3L0qIWFMk7kcbovE7Xhy7bzdmyT7005"
    "HYkNEnLa+DWJys+9O9+HVMWBLHdQ1uZD5tDobfgui4CiSJL2WqqZR0b+lmqPmwJ8vZKd86psCukBE+SWP+nJR6CM60qsX1vG"
    "iIs41oSFox+WjLCDkwgMvl6nTWs1AauzH4MuwaxsS4uxgJgYoJZQA5ieDUBePCSgDFacmqbpHoNR8X2LQwySswcIUWN9+7wv"
    "SxQJJ9wJnCgTOJi8W1JxVKDup5XlidSzAvVypkj2g6gboMD96L8PzBPBm2a48z0zppWUCS34zWSZJATICgfW+Gxx7Px+Vs1s"
    "8aE1dE2RMnfp70XymNABMDJsMixfyArZbZt2CjAQU4605m6cuEdCkBGQQGrvqaCAvm/o42Zr8cEWDUZTnADEoToaQq3zW4gN"
    "RX3+pNcbl+YWAGOyVc+BTRUVLPyFRVy3odFIaiTDLj4JorQ1QvZTlwPXmacQjc3Dxng1dxADAUCb4SYMIF67z4qgKsx90i/n"
    "pK5Ef8S08tMUkEsTSh6rTsHEvkd1Ulb4yuDwpGjWwMcTy/GEqn6UhF/Xi+s5+PycgRbClphGatzSBA16V1t36vZKH30IR7AQ"
    "U2sat2ztpNf+FWAqSOU5ywhZLk8xqJysi0KSDY8Jl6Z6KAbOwqichGCIo9xJKcgq872ZV+GFdSq9GXB+5k5yRgpSPRS1OYlE"
    "e8XkyQijiu578gir2TbAeUW5kechCLCyxeF20C8W9eHZ2lF55RW5GTK80q1sRszH6zvXVI+rki6huU4UgOgozWISd0UzFteT"
    "NtUchnszHFuUufZT8ZsDK/uMr8sIKufZjrz9s1255idFsZR0aN1YixOsiSsEkT/pqVjMx8ftPgAttS8HPbh/1KETuWBve/Q0"
    "HDRLfDzYUIkTOigBZm9gd6maOtKtLCu6fQqRBDBB0SmAIX+UEqZwY8DaNafWWCnpytD6BIs30G8RWf4sw9vliTGOLzXjOqxV"
    "qJcEDOxh2Z4NlceBNrb0wT/qUQYqIW/scyjaRLVE42U7nsNcdk2tCXdIqRBaib8Azyu4G6KX+qRBOeh/GL9yk6h3VWJgpEnG"
    "pa06Sm0KFele3cwuDbQASZzUoPdvp+vBYlwj1yQHI3nTU2F8rcH593Y7anGwnNfUeBdybyc0iON3WJvUTrWlKWpubeVT8SCP"
    "PU6jgFpyEuQ1j6ZhTV9PjUJ+TrGqQF/4lcdPF/GH7zV7cUMg7/39NWF9CmgX1AjgVTmvriSpFMzrBA55YS2oR/Wj2CDaTBX4"
    "qbZLo1A8Ga8R98lfyRSKTjarCkE4Y1ZUlwQ9XWlCnZ4OJfZtzAEBOVy5Hnp72m52KlEDDMGKcnHQyEwd9f3OtOcV/6vIx4IC"
    "35D/c5fOl3uaftiXLS73k9ThZc0XwvKyCsPDZn09LjsteMerWte+Mo/33jKxLoXEBEV5WAhCxsCyJW67MxrrfGEgQ0vhRU4Z"
    "9wF4MGZvsluocHoNfw81IVwUO7D14NkOiy/VoEFAAq2TmEkgrHtsoQ+9q+LvCtYtb4c82kiodtyMQ0FpRosadtRKWznAIemq"
    "mh8i9m+X3i7kinChIKqyBcI=";
// empty payload: 14 bytes
constexpr std::string_view bzEmpty =
    "QlpoORdyRThQkAAAAAA=";
// two streams, "first stream\n" then "second stream\n" at level 1: 104 bytes
constexpr std::string_view bzMulti =
    "QlpoOTFBWSZTWSoEXTgAAAJRgAAQQAAjIhwAIAAxADAgGmJzC0kIJx4u5IpwoSBUCLpwQlpoMTFBWSZTWYRSkJQAAAXRgAAQ"
    "QAAuA5wAIAAiANDQQNA0BQS9OE8eHi7kinChIQilISg=";
// long runs (see repeatPayload): 624 bytes
constexpr std::string_view bzRepeat =
    "QlpoOTFBWSZTWXT453MAA25/////////////////////////////////////////////wAJcAABJgAJgACYAAAAAAAAAAAAA"
    "AAAAAAAAAAAAAAAAAAAAAAAAJMABMAATAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAABJgAJgACYAAAAAAAAAAAAAAAAAA"
    "AAAAAAAAAAAAAAAAAAABVSqnoTJgCGJjUyYEyMBMBNPSe1RgARppkYAAABGmNMkYhoYATAAEGmATTEyYAARgJgAACDRpjSbS"
    "RQICfxSECAiSUIqEIICUHkkpJUeUSslhLSXEvJgTEmRMzyzzDzSaE1JsecTcnBOSLPPJ0Ts9AnhPSfE/KAex6JQShFDPSPTK"
    "IUUoxRykFJKUeoUsphTSnFPKgVE9UqR6xGFTPXI0iEXCIICEbFBAQiQhBCCEIJD2STEBBBCTFUKqVYq5WCslaK2VwrpXivnt"
    "HtlgPcLCe6WIsZ7x75ZCylmLOWgtJai1lsLaW4t5cC4lyLmXQupdi7l4LyXovZfC+nwHwl+PiL+YAwJHGCI8j5AjDBnxnyGE"
    "MKYY+U+Y+cw59B9J9RiDEmKMWYwxpjjHmQMifWZIyZlDKmWMuZgzJmjNmcM6Z4z5oD7D7T7j7zQn4GiNGaQ0ppjTmoNSfiao"
    "/I1ZrDWn5muNefobA2JsjZm0NqbY25uDcm6N2bw3pvjfn6n7HAOCcI4ZxDinGP3OOcg5JyjlnMOac4550DonSOmdQ6p1jrnY"
    "Oydo7Z/B/J/R/Z3D/D/Tun/HeO+eAkSOQIDViAh4TXH/niJI8Yu5IpwoSDp8c7mA";
// the harness tar of tarFixture(): 1298 bytes
constexpr std::string_view bzTar =
    "QlpoOTFBWSZTWdOnetYAAfr///////f//////////////+v////////u9/////+f//79wALczst3dccUMSmEYGiZMBo1NNNP"
    "SY0NAJ6E2ppkxGTAnoTQyZoGgAmJiGj1NDAAmI9J6mAaJpgIxNDNJ6mTGgJjQGRkNANTHqhEqnk1DRso9T9SaNNNNqZqbSPU"
    "0yZPSZGmj1A0aG1PSaPTUyeptNqmE0wBPQj1GRo9T1AaNA9Rmp5JoyYmhoMRozQ0j0h5IGmmmjTANIyZqeUKU1BqZ6mieptI"
    "8UYZT0jTCeQ0CYBMm0BDJgBBgmhhMACMGkwRgAEyGjJpowgyGmNRtTTTJ6NJiYBDARgADKmpqem0U1HqPUxAAaaeoaBoDTIA"
    "AAaAaBoDEGj1AaABoA0000GjINBoAaGjQ00GgA9Rpo0AGjQABoKHFRWSyor4eLARAhCCVBh3BQA6ZBIAskG1Xg0WbKEtCXAJ"
    "fA1WVXQqSoSkADyb9doSBQwsZ3lwTMKQKkYqgdjwN4mKwCwCAeVVe/NWDojSljhEQgCKcXJ/wKpsIE+Nl8RgdTFfyS/iY8da"
    "SbbK5g4zJNCupRl1z2XkLpgNf99/gjOeY7ysJ4yjYR+rEEBkARAAggE8XI6rnTEVtnFwEIAcvmkzn/KenK7HHIQpFR8OWWPi"
    "kqe8rGYzRjjQDq1SpIBgzxCCABRITEEHRCF5uQctCQA/kqAkAR0dHoj9jINSQAlKWfDq3K2md8NLpiAUIh1yEed6zC2GWn9q"
    "xJ1xsS6fpJVKrJKKVSRRtHkWeumiOLv+nkU8l9cli/WFID0QBzb4Y99St77fc6LwJYibNlTz18mPxiJdXiWKeLPbXO6ugd6j"
    "bopp8wABBC28pW3Ve0KH7f6BujTZAKFjfEfjEkG6zmhylAUWI9rWnUR//DLOLvhr5ag9RkU5w8oiIqdm018eEDuwXA1yBGqS"
    "RdCdxDgx55YIOcix8cHAQAQSpwxfRDEeTQeE8SjYnmxcjRWthIIz6G5BCrLsl3qmg6l7gGIhmRX+Evx4e2EESCKAbkfkmEP1"
    "3HhiMNOmaKxjJSV3TJqBZ7JY/JLDA9wcNQQhL9n4GRu60HikdsiZeXlLjNVcnbNjS29Mf0EzFVfJ97mmH1kqME/yqCTxKSeN"
    "R2CUvw+b2YiF3yABBb7RCIWvVyKowcwXjh5QH4sXQmta6cy45RGis1qBbIIXviO3H25Ri9FVJ+oNpgwOXipLjZzz5O3jYyb1"
    "c53lz6cQQSLM6WouWcmoS2HIWMJv8aZkZtEm61habyTX06DqXKdpp6z0vjeVcq69NLOvmzWHH0KW7xQUnpY+Zh5ocknsYNeM"
    "kHdfIY+3HZUioI3jKVM06lyiM/ojygBE2TvGi74Tx0YQxiTKaFprxJCFEMHRJoA7xR5RALFfRt7tL0fyv9rSCHd8VMMvFzg2"
    "0z4Y91P+wSYbyV7s+4dhTjXlzvAUxHpZEmxriThdWn3PjyM5f8Go4o6sBkgbzj9hB1rXVeLxkZXfD2fPrZQQ/Wal0x4Uyh92"
    "pyCpbuC9xjm9z0UMkkdrSenaIwPB0qrGnNJDlF6k81r8RcXGI6GSZuFOgx2Vt0HqF9d42vPWytoZrT+8S/rdUyZf3/A1l+e3"
    "/nCthW06kLNAnJ7Y5mNbwkpBTjDk0wHwwALYNlbkTfoYoKYt0G7LFkpqQgQACa90KWe9Leb2KFICoBvt+Tj/xdyRThQkNOne"
    "tYA=";
// French text with accents: 232 bytes
constexpr std::string_view bzFrench =
    "QlpoOTFBWSZTWUn29BAAABTf/QAwQIEAEAQEAQA/p98AQAAcAFT5hSyaABAAMAC7TGGhpoAaAAZABk0YVHqaAxMgAA0AAANE"
    "CaaRtTaIyaBhGQyBpOuUxSEAxU/PG1TCYYOZKrVYbM0sOutl885YNTZBxuQM6AEC5SjGqJMQm6QIsFwFJOwyqxQclpjqLOUG"
    "UOltDrS5rYgoxdCdguDTg9azs2B0gmixFDdZgTQQGk9STTE1US5Gvujb2Wh0mmgx0AIaGRGZOKo+vlGVMrBQnLKJ53ym7P6g"
    "vxkfnTEoXckU4UJBJ9vQQA==";
// randomised block (legacy), three tables, first 1200 bytes of the text: 203 bytes
constexpr std::string_view bzRandomised =
    "QlpoOTFBWSZTWTRBYhuAAWTZgAAQQAB/8D////AwAOtWhFJFHtIam1PJNMnlMZNqBEpJG9IJk8iNHlNNoyBEpJG/Up6gPJAb"
    "UNoyMRTBU/RSgpkKUFKxTQUgU0FOSpsE2wSRiG7fQSkpApSlJJJJJJCS3n6evtjlwvqqqqqqvv/RTAUzFIKYqmYKZilgp2FP"
    "CKZilVTUKdRSCmvMU7hTZS+CYKnIU3in0KaCnQUuFMhTUU2FKkUoKUFMRAPQp6FOwu5IpwoSBogsQ2A=";
// three blocks, six tables, level 1 (see blocksPayload): 1265 bytes
constexpr std::string_view bzBlocks =
    "QlpoMTFBWSZTWc/WmgMAAQrZgAAQQAB/8D////BgAMt77wVJVNqZPQTAmmTamNGQFSVT0mj0IxoRo8pptGQFSVTyg/VPUDyI"
    "DahtGQFSVTamT0EwJpk2pjRkBUlU9Jo9CMaEaPKabRkBUlU8oP1T1A8iA2obRkbw3QfsGIdIMYLAvgqC8OMGpGupKRsoVVVV"
    "VVKN9enzt3b9N3Djbbbba36GEGcFBlBnA1C6DiHOBlB7waIOkFQYBogzg1wdQ7Q+oNIOcF0HAOUGsF0DGDGDahPQeg9mKCsk"
    "yms1LmvF4AAW7//7n2/+l3/jb7vv+f6f/e/fft//e/b26b6NX//3e/3ty1wAJW997vvJPUZPUwTaNGRqeptGp5A1Nqek2U02"
    "o8BCYaDKbU9JtTZT1MT1No1NqYym0J6GTUw1MNGo0ybRqejJtQZCbRppiNMyiT1MExpPQ0ZJ6amCegaTJ6TxI9JmTE1HoaaN"
    "Jk9J6T00T1M1PQT0mm0nkR6GTUxlPU2QmT0mNJ6m0bUGjSbRppiaPCiT1G1NDIxPKe1R6nqMmnoj0Rp6jZQyNkwkaep6JtI0"
    "9RkzU009T1M1NMhvUm0h6aZNDTQMgABo0zUNqaD0mJtIbGqJPUZPUwTaNGRqeptGp5A1Nqek2U02o8BCYaDKbU9JtTZT1MT1"
    "No1NqYym0J6GTUw1MNGo0ybRqejJtQZCbRppiNMyiT1MExpPQ0ZJ6amCegaTJ6TxI9JmTE1HoaaNJk9J6T00T1M1PQT0mm0n"
    "kR6GTUxlPU2QmT0mNJ6m0bUGjSbRppiaPCiT1G1NDIxPKe1R6nqMmnoj0Rp6jZQyNkwkaep6JtI09RkzU009T1M1NMhvUm0h"
    "6aZNDTQMgABo0zUNqaD0mJtIbGqSX662JJQWECiezuHRATAXYHHkE/Idqt5dwACH/+EtKEGk0GnNujokeyVd1yafRIJF1kFm"
    "WdhbGL6U05eVgYTTQRMx8BbiIR7Vamr8fVvOLE0Tk9mZPOZ579IRe0BRVWF8MEcfPewVIisT6qBJCE1Hrpk7vIeTv6rm1mbL"
    "kn1ybilbnMcMclYkQGxre3rV/SeF2iHJNAdPr+9JRrUHD9CF3L7e2+A5kEE/pHw7tcLrMuiG04fwuRz/wyzeq2U3P9QxrCzW"
    "TF6zCxbZHU+3tj97O/O1KIo2cZlZJtHhnXMTRHoDG+G3QxoetazoTMy8j1iQS/NcDgMp8yxZeVAANS02LdQyve7cMTzlGqb8"
    "DyK4BsC7u7iy4zjlMIYSm3R39tFj4cuN2YPwBf8JFfbxB57KKoHSvi1oBx8jVzSEJqximkgHNFCZx15vkYZGM8Qxg1dCixfQ"
    "XuqYaECTjMr6YvstSxPBHdvudXkdhbwLG3IBZud6ewxQVkmU1kqZ2MsAAE12YAAEEAAf/A////wYADLe+8FSkmmk9EyaeSaZ"
    "NqY0ZAVKRGo/UBHoRo2pptGQFSimmo/VNMh4oDahtTZIFSkmmk9EyaeSaZNqY0ZAVKRGo/UBHoRo2pptGQFSimmo/VNMh4oD"
    "ahtTZJfBdB+hnB0DMK4MQpBjBxg1Qbd22WWWIsssLLKTdSlKUv4cbtOm6/hxrWta2t9wcAzgpBhBmg1g3B0g6oMoPeDQHUKQ"
    "YQaAzDXB2gvvD4DQOoboOcH8GobkGcGYfcE9QeoPYu5IpwoSCPt274A=";
// two blocks, two tables, level 2: 246 bytes
constexpr std::string_view bzBlocksTwo =
    "QlpoMjFBWSZTWaZLnLMAADqEEKAAIAAACCAAITVNBNUbJG1RHmKCskymshi//ZIABQCzAAAggAD/4H///+BAAhSkFSpU//VS"
    "jT/1UEemKaZPKYybUBUqVP/1Upo/9VGkxiR6jyno0ZNvEbhH9EaiOIjURsEcxGgjmI3CO9HhojTRGmiNBr8f1ZFtsi22Rbbb"
    "bbbbbbbbVt4W3Zt8d2/hmZmZmZmZmZmZmZmZmZmZ/xHcI5CNBGwRxCOgiiPcR8hHQR+RGwR6iNBHIRsEaiO4R7iPuI8xHMR8"
    "CKI4iOgjqIoR1EdRHoJJ9CPoR2F3JFOFCQQMjHrg";
// 1 KiB of zero blocks, level 9: 42 bytes
constexpr std::string_view bzEmptyTar =
    "QlpoOTFBWSZTWXT1rfcAAARAAMAAAAggADCAKmlFrDi7kinChIOnrW+4";
// the harness tar as two concatenated streams, cut at 1536: 1370 bytes
constexpr std::string_view bzTarTwoStreams =
    "QlpoOTFBWSZTWZNNkycAAEvfgMmQQAHngAABAEBuVt5ACIggAHQSqeoaaGQGQGgZBKp6jIeoGgMgaAjStiHyzgDGRLhQrcg0oAQD"
    "mU1tHNMEJBQgTDn0Ew2lEVOI9pWpyydAYwQ16ygQjmL77RZKq0h6RJRJEZDnh+LuSKcKEhJpsmTgQlpoOTFBWSZTWafRXKMAAbB/"
    "//////f/////////v////+v////////u9/////+f//79wAK85LNq3RQqppGg9RhGm0jan6o9Rpk9Rk9J5Qaep6Q8p6g9CNMg8kGT"
    "T1GmmnqB6mIaPSBvVPUYDICabU2JGCNqDQMahk9TyjaR6mnqPU2pk09J6ep6gJmp6bVEAAAGQAAAABoAAAADRoADQAGgAAAABoAA"
    "AAAAAAAAAAAAA0AiVMp6mbVHpo0E/URk3qepqDJpgjE0ZNpB6T0TanqYjBqepgaJppoDQwGiNPUBhDQ000DCMJpiMEaepgahtAI0"
    "whoNqZAemowZRRpqehT0h+qaaeoAPU0yaDRkGmQBkAADQDQwgaZHqaaABoAMgNDEADRoDQ0HpABozUAABoANAaCkxcdHuYFSCAg0"
    "pIRErhIEg0BINnhVYW05MhJC4Ie1GCqWBCCHgA+SaVYEmkwcn23gETqINEmxSJ/v0vGR0QyBinO3dvfSfcroz5QQgBGbJOqa9gKa"
    "FIZ/eWgSrnxLfpLu0BcwPxTR/NLZ701nHJvHMmP+WWvZNSd3LSyq0NiYVdracB2ADyxDgAgPdeL4Ow6HJRvjPpRCANW8Mab8EVGP"
    "viV/iD12Z9LjuNG8vP7yGgpalXLqWbZLoRtkpOwUtgF6Ia3N9YEA14hAIBlZXWJ1qhAKq3g074x0Tvgx7aAQBFKgJ868iywrKimW"
    "cxX25GRcS7FoQGYh0m/GutAYNKhgZBAQbI1W9GNLQJla+ZiF7NuvVbs61NaKZmSFEL5nbtlGRSy8WiyyT/G42+98ZDi5+3ggAcgR"
    "bNCraWeRTa6QfiPGMuYFDcRjw3Qiu6fCdqZ2WykOriY47jvK2WPvIlrY+xmTiOPKjyDKjV4ARrarQNeJIqHsolEX3pbeZNyB+B8g"
    "2CSJr3O3WPgfmuZtSby5HMkti8q2QghDyQQ7I0rUdO9wGejVpZTW+OKeBAIJwuC3i4DEILf/QmxbNtlHXfq0yEfTQzDiEkLApRoK"
    "iBrjLBvz+1oP7+qu5nNrDOnwiYals3fkkcmsvVFTnS1oqxQzI/lY2cSsRxKazIWcfRhNolGAACDDed4IDiaOouft/u3SIzqzNCLW"
    "HNRzcWaK924TwieOROcm2JD62rccxT3Vdse0AWYxUVycny881IOArSXrGEJuIzcn3oqq/QyHuo/cGtwerd6lxAL0R0yYxg0BD08/"
    "zUY5bYWMklxIaZHaCzqIpBej3WSXX8CVUEgWc8bosKMUeYD2QGEFPr84ssfw0WdCxGbxM0r45oElyeTgQXiaxhLDGwBC0fbBwbQp"
    "mt30As4Od8rNAEbyafILK2XwcOkfrPT7a6GNRpNHBt3odfl7U9FNpgkwOB2QvcNfGcMsZ3FT20W/kmhiGTSN3S4ShwXXe39ySeKK"
    "s49pcNqyQqTNRzuigRf13VaCp6QUcqfNKeGmclv1NvWrDpRjEKLJOt4aJQNUPOV5wFB2tZ9SB+3EO1VhAO177JqAFjoN/GFu2CP3"
    "hm0Zp0uwqRKJiKWapMQNltFMqupqe8+3Xr1+NADeWddX9KQezcQwanw5QihEmirYcABswi85K0JjI68fYLFjxr3QAAJoJ9pJ7sHP"
    "4LPuoyUxR10N/xdyRThQkKfRXKM=";
// a tar header declaring 1 GiB, then 1 GiB of zeros, level 9: 859 bytes
constexpr std::string_view bzTarBomb =
    "QlpoOTFBWSZTWdF0WbAFfjrbgMmAQAHngBAAciOeEAAIIAByG1UAaaaAxDygikmhoTRgBM2oeIoAqqJUACAqqJ95xtpdKloAgKqi"
    "QEdbfJjOBNJGUEZynhpKqIO+u+nkzWz+bB5u+6ASSAAQvzFBWSZTWQ4J4t8BX45AAMAAAAggADCATUZCoCWpCoCXMUFZJlNZDgni"
    "3wFfjkAAwAAACCAAMIBNRkKgJakKgJcxQVkmU1kOCeLfAV+OQADAAAAIIAAwgE1GQqAlqQqAlzFBWSZTWQ4J4t8BX45AAMAAAAgg"
    "ADCATUZCoCWpCoCXMUFZJlNZDgni3wFfjkAAwAAACCAAMIBNRkKgJakKgJcxQVkmU1kOCeLfAV+OQADAAAAIIAAwgE1GQqAlqQqA"
    "lzFBWSZTWQ4J4t8BX45AAMAAAAggADCATUZCoCWpCoCXMUFZJlNZDgni3wFfjkAAwAAACCAAMIBNRkKgJakKgJcxQVkmU1kOCeLf"
    "AV+OQADAAAAIIAAwgE1GQqAlqQqAlzFBWSZTWQ4J4t8BX45AAMAAAAggADCATUZCoCWpCoCXMUFZJlNZDgni3wFfjkAAwAAACCAA"
    "MIBNRkKgJakKgJcxQVkmU1kOCeLfAV+OQADAAAAIIAAwgE1GQqAlqQqAlzFBWSZTWQ4J4t8BX45AAMAAAAggADCATUZCoCWpCoCX"
    "MUFZJlNZDgni3wFfjkAAwAAACCAAMIBNRkKgJakKgJcxQVkmU1kOCeLfAV+OQADAAAAIIAAwgE1GQqAlqQqAlzFBWSZTWQ4J4t8B"
    "X45AAMAAAAggADCATUZCoCWpCoCXMUFZJlNZDgni3wFfjkAAwAAACCAAMIBNRkKgJakKgJcxQVkmU1kOCeLfAV+OQADAAAAIIAAw"
    "gE1GQqAlqQqAlzFBWSZTWQ4J4t8BX45AAMAAAAggADCATUZCoCWpCoCXMUFZJlNZDgni3wFfjkAAwAAACCAAMIBNRkKgJakKgJcx"
    "QVkmU1kOCeLfAV+OQADAAAAIIAAwgE1GQqAlqQqAlzFBWSZTWQ4J4t8BX45AAMAAAAggADCATUZCoCWpCoCXMUFZJlNZXFubjwCK"
    "WsgAwAAEAAAIIAAwzAUpppKRIbClIkPF3JFOFCQVUCemQA==";
// 42 empty files in 6 folders, three blocks of 14 headers each, level 1: 552 bytes (the blocks start at bytes 4, 181, 358)
constexpr std::string_view bzTarBlocks =
    "QlpoMTFBWSZTWbIRTFkAAdxbgMiAQAH/4EAAdaAeQAgAIADKUIop6hM0Seo0ybKeQRRNRHppE0yZM0acC4gsgiW0tEa96w1q/vW4"
    "uAtgXQFoXAiQAsCwXOOIuaXx0/fIuml78aqqqqqthaFygBC+HQW+VQP5gUD35FvAWULqZuFhvqnAGZZJkhMYugUkiYVmJhJNBZeY"
    "tomJniLhq0oQWBewu4voF4F4F4F5F6F6F5F6FzFsL8MUFZJlNZ66o+4gAB4duAyIBAAf/gQAB1oB5ACAAgAMpQiinqT1NpNGo0ab"
    "KeQRRT1Gqe0mhMmT00abi2BZBE0z7xGnfTGsbVjsLYW4LmC9BbiJACwLFrdI0vnMaHX92Fq9751VVVVVai4IiTD2F6SKB/MCgfgt"
    "ALVMi+xlhesQJWBLDpbrCpEKkkyk3FxqnmLiVUkzmLGFRWCkFAvcXgXyC7i7i7i8C8i8i8C8i3FzF+GKCskyms77ilIwAA9C3AZE"
    "AgAP/wIAA60A8gBEQQAHUoIoSQwU9BMm0nqeUEUJIwSepkaPI1PKfBeajwEUCplOcRjlpdVaaHwW4XIFzBcRchUgBYFgwMMsMcMu"
    "54Nhel2OONrWta1rW7CyrfAoF10uQtSKB7YFA8i2AW1mRZk6AalUzQwhVMk9Oc9JQKioRmZBJoWqT4Fi1RF4szkhERQL9i7gcQns"
    "F2F2F2F3F4F4F3F4FxFyEP8XckU4UJDAYAbl";

// text, 40 lines, checksum and content size: 179 bytes
constexpr std::string_view zsText =
    "KLUv/WRwBy0FALJFFRtgbdqvcsAD6Te2UMAnCIIGg0hkd3d+gEGuLSsJNa8mnmVCzauJZ5hQ82ri2SXUvJp4imERLpkEGEc9"
    "1hsLxYN4ZBXeQJYjeGKwPIyrg+MAM7tqFiYpIPA1A5ui83QynaLzdDKdovN0Mp0tT9F5OplO0Xk6mU7ReTqZzpZT9DydTKfo"
    "PJ1Mp+g8nUxnyyk6T0+mU3SeTqZTdJ72sJxOQghJDwONgUw=";
// text, no checksum: 175 bytes
constexpr std::string_view zsTextPlain =
    "KLUv/WBwBy0FALJFFRtgbdqvcsAD6Te2UMAnCIIGg0hkd3d+gEGuLSsJNa8mnmVCzauJZ5hQ82ri2SXUvJp4imERLpkEGEc9"
    "1hsLxYN4ZBXeQJYjeGKwPIyrg+MAM7tqFiYpIPA1A5ui83QynaLzdDKdovN0Mp0tT9F5OplO0Xk6mU7ReTqZzpZT9DydTKfo"
    "PJ1Mp+g8nUxnyyk6T0+mU3SeTqZTdJ72sJxOQghJDw==";
// text, unknown content size, no checksum: 174 bytes
constexpr std::string_view zsTextStream =
    "KLUv/QBYLQUAskUVG2Bt2q9ywAPpN7ZQwCcIggaDSGR3d36AQa4tKwk1ryaeZULNq4lnmFDzauLZJdS8mniKYREumQQYRz3W"
    "GwvFg3hkFd5AliN4YrA8jKuD4wAzu2oWJikg8DUDm6LzdDKdovN0Mp2i83QynS1P0Xk6mU7ReTqZTtF5OpnOllP0PJ1Mp+g8"
    "nUyn6DydTGfLKTpPT6ZTdJ5OplN0nvawnE5CCEkP";
// incompressible, stored as raw blocks: 1514 bytes
constexpr std::string_view zsBinary =
    "KLUv/WTcBOEuAOlZCwpWkCJDheePzT97xUjjZZDlLCm67E4IUMhwI3WltPRzOu4RYuawI4TrrX/6nsMcF9EQ04pZ1c8QALmR"
    "KIiIRDZ6yRjBsHI2BDiEx5No/wnUB/B5omWBXyb4YU9fY9efw9q5e8EygMHIfcxMGmh65A7UScekf0Zi5V/MB3jDFYchLt+b"
    "CjW2l20ykae51Mvp0BEhYqQTeNOWbcEfkzKO5mKdqqpPDqdODk4OFfB/BGBxYVUN8MBZgbbxtxcn+ygl5v1EfjnKYRk+GPP1"
    "KEmt3eA8GtcSFZE/ZH3tyUqPpTYZcS2l7A2RQ53AQgR3WpOKhzlJEnr9VFnJQDxl0SZI8LT1kiHWSmI21HV0wEXDRfTxVU34"
    "bKbKs2e3/4FruMuVOAdp3dsNBK2nfqEECRNXFrfSNpLiOzNPw6mcbp1+cFis5Jgo4KQVBOazS2boubn4FRSuaVDizryJTjuX"
    "dSP7jCr9sICCzGCajdFGXIvsaC5hK1MmEmyl1NlwsD/zS5Vk/cACdOmkSQv4A94RvG05576k85CCPEAH08LcejPsOJcQ0Zi2"
    "UxQcIJmC60lXAhtgK41Wyq9XOh1zmAaUwtNElhwP+xS96bffMx22Ktae0pLvEIprOt5X6JkfAmptueIk40kth5N7EaTtKszs"
    "P+TwHWpuCc0i/LUAVlR7ChYc00RB+Y7INESeBunA/lOIIWKy07jN+faWFYsgF/FT6+elAyMhWCvgItoJFB8acjKJYdfniYZ5"
    "aWlV5rvjjX2oCLElJqiaAQ5HcVv88pXuP/B+p79CrJ8UG7+0zjFcFdohQsoC/e7ot/Tk3EhzLKSXhhZfAcMbVJg8g6OjDnFZ"
    "RY7q8/Q7EPPjdq4kUD5fpsCLOWvYzsJ7FiQTVnQSpyEVM6Lec2v8AokAgbVQt+Hi909nxblkMAavHgCEhQnJNtrqCOIExKCm"
    "B+319BGEPjfmL1h9ctYOS/MruggMNiXRMOeuexsmA3rwl3DGOH7uGDjUS6cT9UWBL8Dgm1bhGoSMgvFGJ3HQTgK8soSMMPan"
    "QIx/iPSHB0kfhf2dTZ1T/rkaDqcBVjsJA9EAQIdvb/qLupwyiw94FR24DKGe/ta/VjCnIwcE3wzOpLSaSLLMJZUStZ1AURJq"
    "WHqaAM8LreTvE4BZIk9xH0z1E0qIx+ONEyxL9JBDq9hruP7lz/vS00VG7Yiq3LckZ333wGJdKkBUOKuqpSjIQhnnvIKSy07X"
    "UcWLGl3xmp9/5LWXGalGrBrnF0csiAcT4Y+hC3TFPTfWqmlG45BcE16LNh+fiayNbrT7HW232K+ND8ym1l9qjaiIQj34atOl"
    "3VYPwyG5NSU7zCk3FkzzhxvZmTxsnWNJtYuymqqSbZPd8SY3aIsKMKBTbKB610AFDpR0sx+QtsIhj+Paw97AbR1Y9CRe/q+b"
    "qyUV6pHXeGGyGnpstl9SsBHn4QFQ5Zyfa6h66sFDELWZVoqdcQIHxL69ZLcLCXLEsk2CurxXj5uCTn4S2q6kCQvcOZmrZxjd"
    "w15rpGa3X8du3lUB8+AfdX8hnHfUkCBSTJuWLPfGapqmSRtODTmicjLIZ56caIiyHBq5n8LYCDZ639QVeK1zk9DGCudnPcTK"
    "VehhqGduwVJayHP12OwHoenYbP3pM5GYFdACqJWCxFxpW9HKlkaVD+HxhfAFxhR+oCljmb4M4sBXEegYUqiT5AalQLNHCSpj"
    "5eJvFeZjJAk8dDvdSlIE1jXo5+NnnJWraWbvB/BH0tRwWXWIJuAPcNcKVBqxiX9EojyRN3ARlFHhadOHB1/AXbXItdsBXBYF"
    "NKMLnNr/SDk5cx9eSgOWK+tK4ou98NPDClj90atiXyPcshtaHb7ZJ0jJSWUEKC3eTLBQxKIPcrPQIkBtBd//GrYFYsvU48Lk"
    "wSxhnP/C5u9is4RUvCiuFOBZeKdj6RyhpueU4YwKNMci+n4jmZRRajwfFkp5q6h5QojyQiyIT0rCLv/KiqIWOiHmIVz1Dmmz"
    "4YU=";
// the bzRepeat payload: 309 bytes
constexpr std::string_view zsRepeat =
    "KLUv/aSAswIAdAAAGEFBAAIAXDnYxaZhDrClCAA0EABBQgABAgMEBQYHCAkKCwwNDg8QERITFBUWFxgZGhscHR4fICEiIyQl"
    "JicoKSorLC0uLzAxMjM0NTY3ODk6Ozw9Pj9AQUJDREVGR0hJSktMTU5PUFFSU1RVVldYWVpbXF1eX2BhYmNkZWZnaGlqa2xt"
    "bm9wcXJzdHV2d3h5ent8fX5/gIGCg4SFhoeIiYqLjI2Oj5CRkpOUlZaXmJmam5ydnp+goaKjpKWmp6ipqqusra6vsLGys7S1"
    "tre4ubq7vL2+v8DBwsPExcbHyMnKy8zNzs/Q0dLT1NXW19jZ2tvc3d7f4OHi4+Tl5ufo6err7O3u7/Dx8vP09fb3+Pn6+/z9"
    "/v8DAAD9BlY11y7XIwNGB2xIIIPf";
// the harness tar: 1003 bytes
constexpr std::string_view zsTar =
    "KLUv/WQAHe0eADQ2cHJvamVjdC8AMDAwMDY0NDAwMAAwMDc0MTAAIDUAdXN0YXIAMDAAcmVhZG1lLnR4dDYxMTQwNQAgMGhl"
    "bGxvCnNyYzAwMTc3bWFpbi5jcHAzMTE2MjRpbnQgKCkgeyByZXR1cm4gMDsgfQpkYXRhLmJpbjEyNzQxNjExDTIoHZXti7H+"
    "Zs50XR91D5Jt8f/uEIiSnnL80gSFlGYHqEbArPd3YiGv7g1KpccV78icCH1PvrcU2oVFBhwTHGPGfl77CqPRJ0yXke+Ejj+T"
    "97XI1zLp45KtmOol/3T1Ul2LwpKnOHVRa0KNa2/TwHdveL8pyYxPVu+obKKQiEladtOgy71B9ze0rCVjrJHTpt8OoOrf7BDs"
    "Ynni0gJ/w6kv0YPISMEJrKGqzhE7rIFpz00KTmYdSps3l2CfWfQfRBZgVYMCaOSeeSiGLQoWNQqVvEfcZ7FZBa3jquXP5Sej"
    "FPN+fapzNjsqj8oFNaQ6moJIQYPwxr3upUtSSsO1tZyxU30OfdC3Uy7EMErUpV8V0LALQrp0jMlog3Z7m7PWC7/+sEZ75Zej"
    "IojH/4mnuKCURLWc8r2zrOoX7BOZaXnYmntxDG3CXwXZrXB5VzNSFjjLVDTm6CXocl1XwKf38NeJa9XYRI5A3BdC5KBOVTQg"
    "y62KMQxpUgdo//yNn3mO/uw0BavlGaoAs56SeA2JUUVwvEqFuTEI64iIfrA4n6k2N9zsLeORTzZcMu+EUxS4AwDUv1IfHkfL"
    "mqxyrlX6AXHJrT8wUSg/xGOt+ofA0dlGQJxd2IUfbZwM8EzLraya7kfntPvtasTxoTogEH1iwGGG6XPF7tbzD1EVxePvQyGw"
    "f6xrs3fsjb3r3fmF/3E2+B4iCrhaL8Dnw1z6Qpf/EyQECdMo2v8/jVTI3QCnNTHUYv45anV/mjrsDD2RKg/NMbEs28ZerDBZ"
    "vrd90iPE6lvLpoSelqaMnZujx7TqUAHsCz5lynJyrt2JpvPa+jUt35gaJ3aABFHml7XOCJFDbVw+0/EPdCgNUKhW1OaAptYF"
    "PP9b2XhtXPI2IhLkzGwrld6lHvBTEY3VW7HfkenQ/N/1dRjNS2w2kSasXQAAZG9jcy9ndWlkZS5tZDAyNDA3NTYjIEcKY2Fm"
    "w6kxMTQ1MGVzcHJlc3NvLSAgAxmJszrrdD84qIhUPjagKkVunDACJFMHABEHVZidoLKii88aY9URIdb0CaqBLzCaxgag5o6w"
    "KbdSQyBc+1rJ2IBVssOOkgdkDWsDUml3d4Id2DkDNAIoOxWAtWkBU5nMIqYe8A1z1AHTzYr3YAWGYy+DEzwC1GwfEA==";
// the bzFrench payload: 207 bytes
constexpr std::string_view zsFrench =
    "KLUv/STyFQYAMs4sKZAp6f+XFs+rdq/EWLMb4LPKlN64yJYY7N7gJvmS29BtZ/hhjMrXQlECCTJmpXHxuqRWlnQxBwUSZam1"
    "YG1tSleQ1ot+QKyLDWYux7gB8QJChRU3eh40TT0uIZIoChGKT/xxxyUecYg/vHGHR39nvOEMh+4A67tbhkolKzrRVyUnKSsu"
    "VvgkI2NWGpkz9FyNIFHeDZIyppehOjFux5sxm3oHSEP3+1rcvntZs+ITPd+tOBADABRLgHowiOGWkgLP2eVX";
// two frames, "first frame\n" and "second frame\n": 43 bytes
constexpr std::string_view zsMulti =
    "KLUv/SAMYQAAZmlyc3QgZnJhbWUKKLUv/SANaQAAc2Vjb25kIGZyYW1lCg==";
// the text payload, window_log 20, content size unknown, checksum: 178 bytes
constexpr std::string_view zsWindow =
    "KLUv/QRQLQUAskUVG2Bt2q9ywAPpN7ZQwCcIggaDSGR3d36AQa4tKwk1ryaeZULNq4lnmFDzauLZJdS8mniKYREumQQYRz3W"
    "GwvFg3hkFd5AliN4YrA8jKuD4wAzu2oWJikg8DUDm6LzdDKdovN0Mp2i83QynS1P0Xk6mU7ReTqZTtF5OpnOllP0PJ1Mp+g8"
    "nUyn6DydTGfLKTpPT6ZTdJ5OplN0nvawnE5CCEkPA42BTA==";
// the text payload, window_log 27 (the largest accepted), content size unknown, no checksum: 141 bytes
constexpr std::string_view zsWindow27 =
    "KLUv/QCIJQQAsoUUGHBvAyDV33HHVZ9cqqrxd3dXRPin6q/5AhE+196b1yN8rr03b0f4XHtvXo7wufbeDByzUCwTmEhWU6Wn"
    "oRS9pqGONaNBFyKhIJXIpMHuqnQSJimoEYBbu/4Z8DUDETQEDOH//xkCP0sqkcSSIkkiukZVIklPKZWEpM04Z6AQQKoC";
// a frame compressed with a dictionary (id 885228396) that is not available: 34 bytes
constexpr std::string_view zsDict =
    "KLUv/SNsg8M0va0AACA1NTU1B/yC3GJNoW2dqQpPnX44aQ==";

// ---- the payloads the fixtures decode to ---------------------------------------------------------------------------
std::string textPayload() {
    std::string text;
    for (int i = 0; i < 40; ++i) text += std::format("line {:03}: the quick brown fox jumps over the lazy dog\n", i);
    return text;
}
std::string noise(size_t count, uint32_t seed = 2463534242u) {   // xorshift32, high bits
    std::string out;
    for (size_t i = 0; i < count; ++i) {
        seed ^= seed << 13;
        seed ^= seed >> 17;
        seed ^= seed << 5;
        out += static_cast<char>((seed >> 11) & 255);
    }
    return out;
}
std::string repeatPayload() {
    std::string out(100000, 'A');
    out.append(70000, '\0');
    for (int i = 0; i < 3000; ++i) out += "AB";
    for (int i = 0; i < 4; ++i)
        for (int b = 0; b < 256; ++b) out += static_cast<char>(b);
    return out;
}
std::string frenchPayload() {
    return "Les élèves ont étudié à l'école où ça sent le café.\n"
           "Voilà une ligne avec des caractères accentués : àâäçéèêëîïôöùûüÿœ.\n"
           "Œuvres complètes — « guillemets » et tabulation\tici.\n"
           "Dernière ligne sans saut de ligne\n";
}
std::string blocksPayload() {
    const auto text = textPayload();
    return text.substr(0, 900) + noise(1500).substr(0, 400) + text.substr(900, 900);
}
Buffer tarFixture() {
    std::string guide;
    for (int i = 0; i < 20; ++i) guide += "# Guide\n";
    return tarArchive({{"project/", "", '5'},
                       {"project/readme.txt", "hello\n"},
                       {"project/src/", "", '5'},
                       {"project/src/main.cpp", "int main() { return 0; }\n"},
                       {"project/src/data.bin", noise(700, 99)},
                       {"project/docs/guide.md", guide},
                       {"project/caf\xc3\xa9.txt", "espresso"}});
}

Buffer unpack(std::string_view base64) { return take(base64Decode(base64, 1 << 20)); }
std::string str(Bytes b) { return {reinterpret_cast<const char*>(b.data()), b.size()}; }

// ---- bzip2 decoder harness --------------------------------------------------------------------------------------------
struct Decoded {
    BzipOutcome outcome{};
    Buffer data;
    BzipInfo info;
    size_t calls{}, largest{};
};
Decoded decode(Bytes input, uint64_t budget = uint64_t(1) << 32, size_t chunk = 64 * 1024, size_t stopAfter = SIZE_MAX) {
    Decoded out;
    size_t at = 0;
    out.outcome = stream::bzip2Decode(
        [&]() -> Bytes {
            const auto n = std::min(chunk, input.size() - at);
            at += n;
            return input.subspan(at - n, n);
        },
        [&](Bytes part) {
            ++out.calls;
            out.largest = std::max(out.largest, part.size());
            out.data.insert(out.data.end(), part.begin(), part.end());
            return out.calls < stopAfter;
        },
        budget, &out.info);
    return out;
}

// ---- shared helpers -----------------------------------------------------------------------------------------------------
std::byte octetOf(uint64_t value) { return static_cast<std::byte>(value & 255); }
void append(Buffer& out, Bytes more) { out.insert(out.end(), more.begin(), more.end()); }
void append(Buffer& out, std::string_view more) { append(out, bytes(more)); }
Buffer littleEndian(uint64_t value, size_t count) {
    Buffer out(count);
    put(out, 0, value, count);
    return out;
}
bool startsWith(Bytes whole, Bytes prefix) {
    return whole.size() >= prefix.size() && std::equal(prefix.begin(), prefix.end(), whole.begin());
}
// Cuts `sample` at i/16 of its length.
Buffer sixteenth(Bytes sample, size_t i) { return Buffer(sample.begin(), sample.begin() + sample.size() * i / 16); }
// One random damage to a copy of `sample`: a cut, flipped bits, overwritten bytes, a damaged header or a duplicated slice.
Buffer mutate(Bytes sample, std::mt19937& rng) {
    Buffer out(sample.begin(), sample.end());
    switch (rng() % 5) {
    case 0: out.resize(rng() % out.size() + 1); break;
    case 1: for (auto k = 1 + rng() % 4; k--;) out[rng() % out.size()] ^= octetOf(uint64_t(1) << (rng() % 8)); break;
    case 2: for (auto k = 1 + rng() % 3; k--;) out[rng() % out.size()] = octetOf(rng()); break;
    case 3: for (auto k = 1 + rng() % 3; k--;) out[rng() % std::min<size_t>(out.size(), 48)] = octetOf(rng()); break;
    default: {
        const auto from = rng() % out.size(), count = std::min<size_t>(rng() % 64 + 1, out.size() - from);
        const Buffer slice(out.begin() + from, out.begin() + from + count);
        out.insert(out.begin() + rng() % out.size(), slice.begin(), slice.end());
    }
    }
    return out;
}
std::shared_ptr<IByteStream> memory(const Buffer& data) { return take(IByteStream::fromMemory(data)); }
}

EVE_TEST(stream_bzip2_decodes_every_fixture_byte_for_byte) {
    const auto text = textPayload();
    for (const auto& [packed, level] : {std::pair<std::string_view, unsigned>{bzText, 9}, {bzTextLevel1, 1}}) {
        const auto result = decode(unpack(packed));
        CHECK(result.outcome == BzipOutcome::finished);
        CHECK(str(result.data) == text);
        CHECK(result.info.level == level && result.info.streams == 1 && result.info.blocks == 1);
        CHECK(result.info.output == text.size() && !result.info.trailing);
    }

    auto result = decode(unpack(bzBinary));
    CHECK(result.outcome == BzipOutcome::finished && str(result.data) == noise(1500));

    result = decode(unpack(bzEmpty));
    CHECK(result.outcome == BzipOutcome::finished && result.data.empty());
    CHECK(result.info.streams == 1 && result.info.blocks == 0 && result.info.level == 9);

    result = decode(unpack(bzMulti));
    CHECK(result.outcome == BzipOutcome::finished && str(result.data) == "first stream\nsecond stream\n");
    CHECK(result.info.streams == 2 && result.info.blocks == 2 && result.info.level == 9);

    result = decode(unpack(bzRepeat));
    CHECK(result.outcome == BzipOutcome::finished && str(result.data) == repeatPayload());
    CHECK(result.largest <= 64 * 1024 && result.calls >= 3);   // streamed in bounded chunks

    result = decode(unpack(bzFrench));
    CHECK(result.outcome == BzipOutcome::finished && str(result.data) == frenchPayload());

    result = decode(unpack(bzRandomised));
    CHECK(result.outcome == BzipOutcome::finished && str(result.data) == textPayload().substr(0, 1200));

    result = decode(unpack(bzBlocks));
    CHECK(result.outcome == BzipOutcome::finished && str(result.data) == blocksPayload());
    CHECK(result.info.blocks == 3 && result.info.level == 1);

    result = decode(unpack(bzBlocksTwo));
    CHECK(result.outcome == BzipOutcome::finished);
    CHECK(str(result.data) == repeatPayload().substr(0, 30000) + textPayload());
    CHECK(result.info.blocks == 2 && result.info.level == 2);

    result = decode(unpack(bzTar));
    CHECK(result.outcome == BzipOutcome::finished);
    CHECK(result.data == tarFixture());
}
EVE_TEST(stream_bzip2_result_does_not_depend_on_input_chunking) {
    const auto packed = unpack(bzBlocks);
    const auto expected = blocksPayload();
    for (const size_t chunk : {size_t(1), size_t(2), size_t(3), size_t(7), size_t(100), size_t(4096)}) {
        const auto result = decode(packed, uint64_t(1) << 32, chunk);
        CHECK(result.outcome == BzipOutcome::finished && str(result.data) == expected);
    }
}

// ---- Zstandard decoder: harness and hand-assembled frames -------------------------------------------------------------
namespace {
using Clock = std::chrono::steady_clock;
double secondsSince(Clock::time_point start) { return std::chrono::duration<double>(Clock::now() - start).count(); }

struct ZDecoded {
    ZstdOutcome outcome{};
    Buffer data;
    ZstdInfo info;
    size_t calls{}, largest{};
};
ZDecoded zdecode(Bytes input, uint64_t budget = uint64_t(1) << 32, size_t chunk = 64 * 1024, size_t stopAfter = SIZE_MAX) {
    ZDecoded out;
    size_t at = 0;
    out.outcome = stream::zstdDecode(
        [&]() -> Bytes {
            const auto n = std::min(chunk, input.size() - at);
            at += n;
            return input.subspan(at - n, n);
        },
        [&](Bytes part) {
            ++out.calls;
            out.largest = std::max(out.largest, part.size());
            out.data.insert(out.data.end(), part.begin(), part.end());
            return out.calls < stopAfter;
        },
        budget, &out.info);
    return out;
}

// Frames assembled by hand from raw and RLE blocks, the only kinds that need no compressor. They carry no checksum.
Buffer zHeader(unsigned windowLog, std::optional<uint64_t> content = {}, uint32_t dictionary = 0, bool checksumFlag = false,
               bool singleSegment = false) {
    Buffer out = buffer("\x28\xb5\x2f\xfd"sv);
    unsigned sizeFlag = 0;
    uint64_t stored = content.value_or(0);
    if (content) {
        if (singleSegment && *content < 256) sizeFlag = 0;
        else if (*content >= 256 && *content < 256 + 65536) { sizeFlag = 1; stored = *content - 256; }
        else sizeFlag = *content <= 0xffffffffu ? 2 : 3;
    }
    const unsigned dictionaryFlag = dictionary == 0 ? 0 : dictionary < 256 ? 1 : dictionary < 65536 ? 2 : 3;
    out.push_back(octetOf(sizeFlag << 6 | (singleSegment ? 0x20 : 0) | (checksumFlag ? 4 : 0) | dictionaryFlag));
    if (!singleSegment) out.push_back(octetOf((windowLog - 10) << 3));
    append(out, littleEndian(dictionary, dictionaryFlag == 3 ? 4 : dictionaryFlag));
    if (content) append(out, littleEndian(stored, sizeFlag == 0 ? 1 : sizeFlag == 1 ? 2 : sizeFlag == 2 ? 4 : 8));
    return out;
}
Buffer zBlock(bool last, unsigned type, uint32_t size) { return littleEndian((last ? 1u : 0u) | type << 1 | size << 3, 3); }
Buffer zRaw(std::string_view data, bool last = true) {
    auto out = zBlock(last, 0, static_cast<uint32_t>(data.size()));
    append(out, data);
    return out;
}
Buffer zRle(char value, uint32_t count, bool last = true) {
    auto out = zBlock(last, 1, count);
    out.push_back(static_cast<std::byte>(value));
    return out;
}
Buffer zFrame(Buffer header, std::initializer_list<Buffer> blocks) {
    for (const auto& block : blocks) append(header, block);
    return header;
}
// `data` in raw blocks of at most 128 KiB, in one frame.
Buffer zStored(std::string_view data, std::optional<uint64_t> content = {}, unsigned windowLog = 20) {
    Buffer out = zHeader(windowLog, content);
    size_t at = 0;
    do {
        const auto part = data.substr(at, 128 * 1024);
        at += part.size();
        append(out, zRaw(part, at == data.size()));
    } while (at < data.size());
    return out;
}
// `count` RLE blocks of 128 KiB each, 32768 times smaller than what they produce.
Buffer zRuns(size_t count, char value = 0, bool declare = false) {
    Buffer out = zHeader(20, declare ? std::optional<uint64_t>(count * 128 * 1024) : std::nullopt);
    for (size_t i = 0; i < count; ++i) append(out, zRle(value, 128 * 1024, i + 1 == count));
    return out;
}
Buffer zSkippable(unsigned nibble, size_t payload) {
    Buffer out = buffer("\x50\x2a\x4d\x18"sv);
    out[0] = octetOf(0x50 | nibble);
    append(out, littleEndian(payload, 4));
    out.resize(out.size() + payload, std::byte{0x5a});
    return out;
}
// The skippable frame that closes a seekable file: one (packed, unpacked) entry per frame.
Buffer zSeekTable(std::initializer_list<std::pair<uint32_t, uint32_t>> frames) {
    Buffer out = littleEndian(0x184D2A5E, 4);
    append(out, littleEndian(frames.size() * 8 + 9, 4));
    for (const auto& [packed, unpacked] : frames) {
        append(out, littleEndian(packed, 4));
        append(out, littleEndian(unpacked, 4));
    }
    append(out, littleEndian(frames.size(), 4));
    out.push_back(std::byte{0});
    append(out, littleEndian(0x8F92EAB1, 4));
    return out;
}
bool allZero(const Buffer& data) { return std::ranges::all_of(data, [](std::byte b) { return b == std::byte{0}; }); }
}

EVE_TEST(stream_zstd_decodes_every_fixture_whatever_the_input_chunking) {
    const auto text = textPayload();
    struct Row {
        std::string_view name, packed;
        std::string expected;
        size_t frames;
    };
    const std::vector<Row> rows{
        {"text", zsText, text, 1},
        {"plain", zsTextPlain, text, 1},
        {"stream", zsTextStream, text, 1},
        {"binary", zsBinary, noise(1500), 1},
        {"repeat", zsRepeat, repeatPayload(), 1},
        {"french", zsFrench, frenchPayload(), 1},
        {"multi", zsMulti, "first frame\nsecond frame\n", 2},
        {"window", zsWindow, text, 1},
        {"window27", zsWindow27, text, 1},
    };
    for (const auto& row : rows) {
        const auto result = zdecode(unpack(row.packed));
        CHECK_AT(result.outcome == ZstdOutcome::finished, row.name);
        CHECK_AT(str(result.data) == row.expected, row.name);
        CHECK_AT(result.info.frames == row.frames && result.info.output == row.expected.size(), row.name);
        CHECK_AT(!result.info.trailing && result.largest <= 128 * 1024, row.name);
    }
    const auto tar = zdecode(unpack(zsTar));
    CHECK(tar.outcome == ZstdOutcome::finished && tar.data == tarFixture());

    for (const auto& [packed, expected] : {std::pair<std::string_view, std::string>{zsText, text},
                                           {zsTextStream, text},
                                           {zsMulti, "first frame\nsecond frame\n"},
                                           {zsBinary, noise(1500)}}) {
        const auto input = unpack(packed);
        for (const size_t chunk : {size_t(1), size_t(2), size_t(3), size_t(7), size_t(100), size_t(4096)}) {
            const auto result = zdecode(input, uint64_t(1) << 32, chunk);
            CHECK_AT(result.outcome == ZstdOutcome::finished && str(result.data) == expected, chunk);
        }
    }
}
EVE_TEST(stream_zstd_budget_is_exact_and_the_sink_can_stop) {
    const auto packed = unpack(zsText);
    const auto text = textPayload();
    auto result = zdecode(packed, text.size());
    CHECK(result.outcome == ZstdOutcome::finished && result.data.size() == text.size());
    result = zdecode(packed, text.size() - 1);
    CHECK(result.outcome == ZstdOutcome::budget && result.info.output == text.size() - 1);
    CHECK(str(result.data) == text.substr(0, text.size() - 1));
    result = zdecode(packed, 0);
    CHECK(result.outcome == ZstdOutcome::budget && result.data.empty() && result.info.output == 0);
    result = zdecode(packed, uint64_t(1) << 32, 64 * 1024, 1);
    CHECK(result.outcome == ZstdOutcome::stopped && result.calls == 1 && result.info.output == text.size());

    const auto empty = zFrame(zHeader(20), {zRaw("")});
    result = zdecode(empty, 0);
    CHECK(result.outcome == ZstdOutcome::finished && result.data.empty() && result.info.frames == 1);
}
EVE_TEST(stream_zstd_detects_damage_and_truncation) {
    const auto packed = unpack(zsText);
    for (size_t back = 1; back <= 4; ++back) {   // the content checksum closes the frame
        auto damaged = packed;
        damaged[damaged.size() - back] ^= std::byte{0x55};
        CHECK_AT(zdecode(damaged).outcome == ZstdOutcome::corrupt, back);
    }
    for (const size_t at : {size_t(20), packed.size() / 2, packed.size() - 20}) {
        auto damaged = packed;
        damaged[at] ^= std::byte{0xff};
        CHECK_AT(zdecode(damaged).outcome != ZstdOutcome::finished, at);
    }
    CHECK(zdecode(zFrame(zHeader(20), {zBlock(true, 3, 4)})).outcome == ZstdOutcome::corrupt);   // reserved block type
    CHECK(zdecode(zFrame(zHeader(20, 50), {zRaw("short")})).outcome == ZstdOutcome::corrupt);    // wrong declared size
    CHECK(zdecode(bytes("this is not a compressed stream")).outcome == ZstdOutcome::corrupt);
    CHECK(zdecode(bytes("\x28\xb5\x2f")).outcome == ZstdOutcome::truncated);

    const auto text = textPayload();
    struct Row {
        std::string_view name, packed;
        std::string expected;
    };
    const std::vector<Row> rows{{"text", zsText, text},
                                {"binary", zsBinary, noise(1500)},
                                {"repeat", zsRepeat, repeatPayload()},
                                {"window", zsWindow, text}};
    for (const auto& row : rows) {
        const auto whole = unpack(row.packed);
        for (size_t i = 1; i < 16; ++i) {
            const auto result = zdecode(sixteenth(whole, i));
            CHECK_AT(result.outcome == ZstdOutcome::truncated, std::format("{} {}/16", row.name, i));
            CHECK_AT(startsWith(bytes(row.expected), result.data), std::format("{} {}/16", row.name, i));
        }
    }
    const auto tar = unpack(zsTar);
    for (size_t i = 1; i < 16; ++i) CHECK_AT(zdecode(sixteenth(tar, i)).outcome == ZstdOutcome::truncated, i);

    const auto multi = unpack(zsMulti);   // the first frame ends at byte 21
    auto result = zdecode(Bytes(multi).first(21));
    CHECK(result.outcome == ZstdOutcome::finished && str(result.data) == "first frame\n" && result.info.frames == 1);
    result = zdecode(Bytes(multi).first(25));
    CHECK(result.outcome == ZstdOutcome::truncated && str(result.data) == "first frame\n");
    CHECK(zdecode(Bytes{}).outcome == ZstdOutcome::finished);
}
EVE_TEST(stream_zstd_decodes_hand_built_frames_and_refuses_hostile_ones) {
    for (const unsigned log : {28u, 29u, 31u, 32u, 35u, 41u}) {
        const auto start = Clock::now();
        const auto result = zdecode(zFrame(zHeader(log), {zRaw("x")}));
        CHECK_AT(result.outcome == ZstdOutcome::window && result.data.empty(), log);
        CHECK_AT(secondsSince(start) < 1.0, log);
    }
    for (const unsigned log : {10u, 17u, 20u, 27u}) {   // up to 128 MiB is accepted
        const auto result = zdecode(zFrame(zHeader(log), {zRaw("abc")}));
        CHECK_AT(result.outcome == ZstdOutcome::finished && str(result.data) == "abc", log);
    }

    const std::string expected = "head-" + std::string(1000, 'x') + "-tail";
    auto result = zdecode(zFrame(zHeader(20), {zRaw("head-", false), zRle('x', 1000, false), zRaw("-tail")}));
    CHECK(result.outcome == ZstdOutcome::finished && str(result.data) == expected);

    result = zdecode(zFrame(zHeader(20, expected.size(), 0, false, true),
                            {zRaw("head-", false), zRle('x', 1000, false), zRaw("-tail")}));
    CHECK(result.outcome == ZstdOutcome::finished && str(result.data) == expected);

    result = zdecode(join({zStored("one "), zFrame(zHeader(20), {zRle('-', 3)}), zStored("three")}));
    CHECK(result.outcome == ZstdOutcome::finished && str(result.data) == "one ---three" && result.info.frames == 3);

    const auto big = std::string(300 * 1024, 'q');   // three raw blocks
    result = zdecode(zStored(big, big.size()));
    CHECK(result.outcome == ZstdOutcome::finished && str(result.data) == big && result.largest <= 128 * 1024);

    for (const bool declared : {false, true}) {
        const auto bomb = zRuns(2000, 0, declared);   // 250 MiB out of 8 kB
        CHECK(bomb.size() < 10000);
        const auto start = Clock::now();
        const auto capped = zdecode(bomb, MiB);
        CHECK_AT(capped.outcome == ZstdOutcome::budget && capped.data.size() == MiB && allZero(capped.data), declared);
        CHECK_AT(secondsSince(start) < 1.0, declared);
    }
    const auto one = zdecode(zFrame(zHeader(17), {zRle('z', 128 * 1024)}));   // the largest block, 4 bytes long
    CHECK(one.outcome == ZstdOutcome::finished && one.data.size() == 128 * 1024 && one.data[0] == std::byte{'z'});
}
EVE_TEST(stream_zstd_skips_skippable_frames_and_ignores_trailing_bytes) {
    const auto text = unpack(zsText), multi = unpack(zsMulti);
    const std::string expected = textPayload() + "first frame\nsecond frame\n";
    auto result = zdecode(join({zSkippable(0, 5), text, zSkippable(15, 0), multi, zSkippable(3, 100)}));
    CHECK(result.outcome == ZstdOutcome::finished && str(result.data) == expected && !result.info.trailing);
    CHECK(result.info.frames == 6);

    result = zdecode(join({zSkippable(7, 10), zSkippable(8, 0)}));
    CHECK(result.outcome == ZstdOutcome::finished && result.data.empty() && result.info.frames == 2);

    for (size_t stray = 1; stray <= 3; ++stray) {   // padding after the last frame
        result = zdecode(join({text, Buffer(stray, std::byte{0})}));
        CHECK_AT(result.outcome == ZstdOutcome::finished && result.info.trailing, stray);
        CHECK_AT(str(result.data) == textPayload(), stray);
    }
    result = zdecode(join({text, buffer("trailing garbage, not a frame")}));
    CHECK(result.outcome == ZstdOutcome::finished && result.info.trailing && str(result.data) == textPayload());

    const auto cut = zSkippable(4, 100);
    CHECK(zdecode(Bytes(cut).first(50)).outcome == ZstdOutcome::truncated);
}
EVE_TEST(stream_zstd_reports_a_missing_dictionary) {
    const auto result = zdecode(unpack(zsDict));
    CHECK(result.outcome == ZstdOutcome::dictionary && result.data.empty());
    CHECK(zdecode(zFrame(zHeader(20, {}, 77), {zRaw("abc")})).outcome == ZstdOutcome::dictionary);
}
EVE_TEST(stream_zstd_frame_headers_probe_and_first_frame) {
    const auto parse = [](std::string_view packed) { return stream::zstdHeader(unpack(packed)); };
    auto header = parse(zsText);
    CHECK(header.status == ZstdHeaderStatus::ok && !header.frame.skippable && header.frame.headerSize == 7);
    CHECK(header.frame.hasContentSize && header.frame.contentSize == 2160 && header.frame.windowSize == 2160);
    CHECK(header.frame.checksum && header.frame.dictionary == 0);

    header = parse(zsTextPlain);
    CHECK(header.status == ZstdHeaderStatus::ok && header.frame.contentSize == 2160 && !header.frame.checksum);
    header = parse(zsTextStream);
    CHECK(header.status == ZstdHeaderStatus::ok && !header.frame.hasContentSize && header.frame.contentSize == 0);
    CHECK(header.frame.windowSize == (uint64_t(1) << 21) && !header.frame.checksum);
    header = parse(zsWindow);
    CHECK(header.status == ZstdHeaderStatus::ok && header.frame.windowSize == (uint64_t(1) << 20) && header.frame.checksum);
    header = parse(zsWindow27);
    CHECK(header.status == ZstdHeaderStatus::ok && header.frame.windowSize == (uint64_t(1) << 27));
    header = parse(zsDict);
    CHECK(header.status == ZstdHeaderStatus::ok && header.frame.dictionary == 885228396u);
    header = parse(zsRepeat);
    CHECK(header.status == ZstdHeaderStatus::ok && header.frame.contentSize == repeatPayload().size());

    header = stream::zstdHeader(zSkippable(5, 20));
    CHECK(header.status == ZstdHeaderStatus::ok && header.frame.skippable && header.frame.headerSize == 8);
    CHECK(header.frame.payload == 20);

    const auto text = unpack(zsText);
    header = stream::zstdHeader(Bytes(text).first(4));
    CHECK(header.status == ZstdHeaderStatus::needMore && header.wanted > 4);
    header = stream::zstdHeader(bytes("XXXXXXXXXX"));
    CHECK(header.status == ZstdHeaderStatus::invalid);
    header = stream::zstdHeader(Bytes{});
    CHECK(header.status != ZstdHeaderStatus::ok);

    for (const unsigned log : {28u, 31u, 32u, 41u}) {
        header = stream::zstdHeader(zHeader(log));
        CHECK_AT(header.status == ZstdHeaderStatus::window, log);
    }
    header = stream::zstdHeader(zHeader(27));
    CHECK(header.status == ZstdHeaderStatus::ok && header.frame.windowSize == (uint64_t(1) << 27));

    CHECK(stream::looksLikeZstd(unpack(zsText)) && stream::looksLikeZstd(unpack(zsDict)));
    for (unsigned nibble = 0; nibble < 16; ++nibble) CHECK_AT(stream::looksLikeZstd(zSkippable(nibble, 0)), nibble);
    CHECK(!stream::looksLikeZstd(bytes("\x28\xb5\x2f")));   // too short
    CHECK(!stream::looksLikeZstd(bytes("\x28\xb5\x2f\xfe")));
    CHECK(!stream::looksLikeZstd(bytes("\x60\x2a\x4d\x18")));
    CHECK(!stream::looksLikeZstd(bytes("\x50\x2a\x4d\x19")));
    CHECK(!stream::looksLikeZstd(bytes("BZh91AY&SY")));
    CHECK(!stream::looksLikeZstd(Bytes{}));

    header = stream::zstdFirstFrame(*memory(text));
    CHECK(header.status == ZstdHeaderStatus::ok && header.frame.contentSize == 2160);

    header = stream::zstdFirstFrame(*memory(join({zSkippable(0, 100), zSkippable(1, 0), zSkippable(15, 3000), text})));
    CHECK(header.status == ZstdHeaderStatus::ok && header.frame.contentSize == 2160 && header.frame.checksum);

    header = stream::zstdFirstFrame(*memory(join({zSkippable(0, 100), zSkippable(1, 0)})));
    CHECK(header.status == ZstdHeaderStatus::invalid);

    Buffer many;
    for (int i = 0; i < 70; ++i) append(many, zSkippable(0, 0));
    append(many, text);
    CHECK(stream::zstdFirstFrame(*memory(many)).status == ZstdHeaderStatus::invalid);

    header = stream::zstdFirstFrame(*memory(unpack(zsDict)));
    CHECK(header.status == ZstdHeaderStatus::ok && header.frame.dictionary == 885228396u);
    header = stream::zstdFirstFrame(*memory(zFrame(zHeader(30), {zRaw("x")})));
    CHECK(header.status == ZstdHeaderStatus::window && header.frame.windowSize == (uint64_t(1) << 30));
    CHECK(stream::zstdFirstFrame(*memory(buffer("just some text"))).status == ZstdHeaderStatus::invalid);
    header = stream::zstdFirstFrame(*memory(zFrame(zHeader(20), {zRaw("")})));   // a file shorter than the 32-byte read
    CHECK(header.status == ZstdHeaderStatus::ok && !header.frame.skippable);
}
EVE_TEST(stream_zstd_unpacked_size_comes_from_headers_and_the_seek_table) {
    const auto size = [](const Buffer& data) {
        return stream::zstdUnpackedSize(*memory(data), Clock::now() + std::chrono::seconds(10));
    };
    const auto text = unpack(zsText), multi = unpack(zsMulti), binary = unpack(zsBinary), open = unpack(zsTextStream);
    auto got = size(text);
    CHECK(got.exact && got.value == 2160);
    got = size(join({text, zSkippable(2, 10), multi, binary}));
    CHECK(got.exact && got.value == 2160 + 12 + 13 + 1500);
    got = size(join({text, open, text}));   // the second frame does not say how large it is
    CHECK(!got.exact && got.value == 2160);
    got = size(join({text, buffer("junk after the frame")}));
    CHECK(!got.exact);
    got = size(Buffer(text.begin(), text.begin() + 100));
    CHECK(!got.exact);
    got = size(zFrame(zHeader(20, 5), {zRaw("hello")}));   // shorter than the header read
    CHECK(got.exact && got.value == 5);
    got = size(join({zFrame(zHeader(20, 5), {zRaw("hello")}), zFrame(zHeader(20, 2), {zRaw("hi")})}));
    CHECK(got.exact && got.value == 7);

    const auto one = zStored("hello, "), two = zStored("seekable world");
    got = size(join({one, two, zSeekTable({{static_cast<uint32_t>(one.size()), 7}, {static_cast<uint32_t>(two.size()), 14}})}));
    CHECK(got.exact && got.value == 21);
    got = size(join({one, two, zSeekTable({{static_cast<uint32_t>(one.size()) + 1, 7}, {static_cast<uint32_t>(two.size()), 14}})}));
    CHECK(!got.exact);   // the table does not describe this file

    const auto expired = stream::zstdUnpackedSize(*memory(text), Clock::now() - std::chrono::seconds(1));
    CHECK(!expired.exact && expired.value == 0);
}
EVE_TEST(stream_zstd_survives_random_damage) {
    struct Sample {
        Buffer packed;
        std::string original;
        bool checksum;
    };
    std::vector<Sample> samples;
    const auto add = [&](std::string_view packed, std::string original, bool checksum) {
        samples.push_back({unpack(packed), std::move(original), checksum});
    };
    add(zsText, textPayload(), true);
    add(zsBinary, noise(1500), true);
    add(zsRepeat, repeatPayload(), true);
    add(zsFrench, frenchPayload(), true);
    add(zsWindow, textPayload(), true);
    add(zsMulti, "first frame\nsecond frame\n", false);
    add(zsTextStream, textPayload(), false);
    add(zsDict, "", false);
    const auto tar = tarFixture();
    samples.push_back({unpack(zsTar), str(tar), true});

    std::mt19937 rng(20240229);
    for (int round = 0; round < 1000; ++round) {
        const auto& sample = samples[static_cast<size_t>(round) % samples.size()];
        const auto damaged = mutate(sample.packed, rng);
        const auto start = Clock::now();
        const auto result = zdecode(damaged, 4 * MiB, 1 + rng() % 200);
        CHECK_AT(secondsSince(start) < 2.0, round);
        CHECK_AT(result.largest <= 128 * 1024 && result.data.size() <= 4 * MiB, round);
        if (sample.checksum && result.outcome == ZstdOutcome::finished)
            CHECK_AT(startsWith(bytes(sample.original), result.data), round);
    }
}

// ---- bzip2 streams assembled by hand --------------------------------------------------------------------------------------
// No encoder produces invalid Huffman tables, oversized runs or a lying block header, so these streams are written bit by
// bit from a description of every field.
namespace {
class BitWriter {
public:
    void put(uint64_t value, unsigned count) {   // most significant bit first
        for (unsigned i = count; i-- > 0;) {
            acc_ = acc_ << 1 | static_cast<unsigned>((value >> i) & 1);
            if (++used_ == 8) {
                out_.push_back(octetOf(acc_));
                acc_ = used_ = 0;
            }
        }
    }
    Buffer finish() {
        while (used_) put(0, 1);
        return std::move(out_);
    }

private:
    Buffer out_;
    unsigned acc_{}, used_{};
};

// CRC-32 with the polynomial 0x04c11db7, most significant bit first, as bzip2 computes it.
uint32_t bzCrc(std::string_view data) {
    static const auto table = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i << 24;
            for (int k = 0; k < 8; ++k) c = (c & 0x80000000u) ? c << 1 ^ 0x04c11db7u : c << 1;
            t[i] = c;
        }
        return t;
    }();
    uint32_t crc = 0xffffffffu;
    for (const unsigned char c : data) crc = crc << 8 ^ table[(crc >> 24 ^ c) & 255];
    return ~crc;
}

constexpr uint64_t bzBlockMagic = 0x314159265359, bzEndMagic = 0x177245385090;
constexpr unsigned unassigned = 1000;   // in BzBlock::symbols: a code that no symbol owns

// Defaults describe a minimal valid block that decodes to "a".
struct BzBlock {
    std::string output = "a";                // what the block decodes to after the final run-length step; feeds the CRC
    std::optional<uint32_t> crc;             // stored block CRC when it must differ from the real one
    uint64_t magic = bzBlockMagic;
    bool randomised = false;
    uint32_t origPtr = 0;
    std::vector<unsigned> used{'a'};         // byte values present in the block
    unsigned groups = 2;                     // number of Huffman tables as written
    std::vector<unsigned> selectors{0};      // table per group of 50 symbols
    std::optional<unsigned> selectorCount;   // written count, when it differs from selectors.size()
    std::vector<unsigned> lengths;           // code length per symbol for every table; empty = 2 bits each
    std::vector<unsigned> symbols{0, 2};     // RUNA, end of block
};
struct BzEnd {
    uint64_t magic = bzEndMagic;
    std::optional<uint32_t> crc;
    bool write = true;
};
std::vector<unsigned> runSymbols(uint32_t n) {   // bijective base 2: 0 is RUNA, 1 is RUNB
    std::vector<unsigned> out;
    while (n) {
        const unsigned digit = (n - 1) & 1;
        out.push_back(digit);
        n = (n - 1 - digit) / 2;
    }
    return out;
}
std::vector<unsigned> repeated(unsigned symbol, size_t count) { return std::vector<unsigned>(count, symbol); }
Buffer bzStream(unsigned level, const std::vector<BzBlock>& blocks, const BzEnd& end = {}) {
    BitWriter out;
    for (const char c : {'B', 'Z', 'h'}) out.put(static_cast<unsigned char>(c), 8);
    out.put('0' + level, 8);
    uint32_t combined = 0;
    for (const auto& block : blocks) {
        const uint32_t crc = block.crc.value_or(bzCrc(block.output));
        combined = std::rotl(combined, 1) ^ crc;
        out.put(block.magic >> 24, 24);
        out.put(block.magic & 0xffffff, 24);
        out.put(crc, 32);
        out.put(block.randomised, 1);
        out.put(block.origPtr, 24);

        unsigned used16 = 0;
        for (const auto value : block.used) used16 |= 0x8000u >> (value / 16);
        out.put(used16, 16);
        for (unsigned high = 0; high < 16; ++high) {
            if (!(used16 & (0x8000u >> high))) continue;
            unsigned map = 0;
            for (const auto value : block.used)
                if (value / 16 == high) map |= 0x8000u >> (value % 16);
            out.put(map, 16);
        }

        out.put(block.groups, 3);
        const unsigned count = block.selectorCount.value_or(static_cast<unsigned>(block.selectors.size()));
        out.put(count, 15);
        std::vector<unsigned> order(16);
        std::iota(order.begin(), order.end(), 0u);
        for (unsigned i = 0; i < count; ++i) {   // move-to-front coded, each value in unary
            const unsigned table = i < block.selectors.size() ? block.selectors[i]
                                   : block.selectors.empty()  ? 0
                                                              : block.selectors.back();
            const auto at = static_cast<unsigned>(std::ranges::find(order, table) - order.begin());
            for (unsigned k = 0; k < at; ++k) out.put(1, 1);
            out.put(0, 1);
            std::rotate(order.begin(), order.begin() + at, order.begin() + at + 1);
        }

        auto lengths = block.lengths;
        if (lengths.empty()) lengths.assign(block.used.size() + 2, 2);
        for (unsigned table = 0; table < block.groups; ++table) {   // delta coded: 10 is +1, 11 is -1, 0 ends a symbol
            unsigned current = lengths.front();
            out.put(current, 5);
            for (const auto length : lengths) {
                for (; current < length; ++current) out.put(2, 2);
                for (; current > length; --current) out.put(3, 2);
                out.put(0, 1);
            }
        }

        std::vector<uint32_t> code(lengths.size());   // canonical codes: by length, then by symbol
        uint32_t next = 0;
        for (unsigned n = 1; n <= 20; ++n) {
            for (size_t i = 0; i < lengths.size(); ++i)
                if (lengths[i] == n) code[i] = next++;
            next <<= 1;
        }
        const unsigned longest = *std::ranges::max_element(lengths);
        for (const auto symbol : block.symbols) {
            if (symbol == unassigned) out.put((uint64_t(1) << longest) - 1, longest);
            else out.put(code.at(symbol), lengths.at(symbol));
        }
    }
    if (end.write) {
        out.put(end.magic >> 24, 24);
        out.put(end.magic & 0xffffff, 24);
        out.put(end.crc.value_or(combined), 32);
    }
    return out.finish();
}
// (00 00 00 00 ff) repeated: five bytes of block that expand to 259 zeros each, at 1.5 bits of stream per 259 bytes.
BzBlock bwtBomb(uint32_t repeats) {
    BzBlock block;
    block.used = {0x00, 0xff};
    block.lengths = {2, 2, 2, 2};
    block.crc = 0;
    block.symbols = {2};
    for (const auto digit : runSymbols(repeats - 1)) block.symbols.push_back(digit);
    block.symbols.push_back(2);
    for (const auto digit : runSymbols(4 * repeats - 1)) block.symbols.push_back(digit);
    block.symbols.push_back(3);
    return block;
}
}

EVE_TEST(stream_bzip2_accepts_legal_structures_nobody_produces) {
    auto result = decode(bzStream(1, {BzBlock{}}));
    CHECK(result.outcome == BzipOutcome::finished && str(result.data) == "a");
    CHECK(result.info.level == 1 && result.info.streams == 1 && result.info.blocks == 1 && !result.info.trailing);

    const auto variant = [](auto&& change) {
        BzBlock block;
        change(block);
        return block;
    };
    std::vector<std::pair<std::string_view, BzBlock>> rows;
    rows.emplace_back("six tables, the last one selected", variant([](BzBlock& b) { b.groups = 6; b.selectors = {5}; }));
    rows.emplace_back("a complete code 1-2-2", variant([](BzBlock& b) { b.lengths = {1, 2, 2}; }));
    rows.emplace_back("twenty-bit codes", variant([](BzBlock& b) { b.lengths = {1, 20, 20}; }));
    rows.emplace_back("twelve-bit run symbol", variant([](BzBlock& b) { b.lengths = {12, 12, 1}; }));
    rows.emplace_back("an incomplete code", variant([](BzBlock& b) { b.lengths = {3, 3, 3}; }));
    rows.emplace_back("18002 selectors", variant([](BzBlock& b) { b.selectorCount = 18002; }));
    rows.emplace_back("32767 selectors, the extra ones ignored", variant([](BzBlock& b) { b.selectorCount = 32767; }));
    rows.emplace_back("randomised flag on a block that the table leaves alone", variant([](BzBlock& b) { b.randomised = true; }));
    rows.emplace_back("sparse symbol map", variant([](BzBlock& b) {
        b.used = {0, 'a', 255};
        b.lengths = {3, 3, 3, 3, 3};
        b.symbols = {2, 0, 4};   // the second byte of the map, then one more of it as a run of 1, then the end
        b.output = "aa";
    }));
    for (const auto& [name, block] : rows) {
        result = decode(bzStream(9, {block}));
        CHECK_AT(result.outcome == BzipOutcome::finished, name);
        CHECK_AT(result.info.blocks == 1 && !result.info.trailing, name);
        CHECK_AT(str(result.data) == block.output, name);
    }
}
EVE_TEST(stream_bzip2_rejects_structures_that_no_encoder_writes) {
    const auto build = [](auto&& change, unsigned level = 9) {
        BzBlock block;
        change(block);
        return bzStream(level, {block});
    };
    std::vector<std::pair<std::string_view, Buffer>> rows;
    rows.emplace_back("no tables", build([](BzBlock& b) { b.groups = 0; }));
    rows.emplace_back("one table", build([](BzBlock& b) { b.groups = 1; }));
    rows.emplace_back("seven tables", build([](BzBlock& b) { b.groups = 7; }));
    rows.emplace_back("no selectors", build([](BzBlock& b) { b.selectorCount = 0; }));
    rows.emplace_back("selector beyond the tables", build([](BzBlock& b) { b.selectors = {2}; }));
    rows.emplace_back("empty symbol map", build([](BzBlock& b) { b.used = {}; b.lengths = {2, 2}; b.symbols = {}; }));
    rows.emplace_back("code length 0", build([](BzBlock& b) { b.lengths = {0, 2, 2}; }));
    rows.emplace_back("code length 21", build([](BzBlock& b) { b.lengths = {21, 2, 2}; }));
    rows.emplace_back("code length grows past 20", build([](BzBlock& b) { b.lengths = {2, 21, 2}; }));
    rows.emplace_back("code length shrinks to 0", build([](BzBlock& b) { b.lengths = {2, 0, 2}; }));
    rows.emplace_back("three codes of one bit", build([](BzBlock& b) { b.lengths = {1, 1, 1}; }));
    rows.emplace_back("over-subscribed at two bits", build([](BzBlock& b) { b.lengths = {1, 1, 2}; }));
    rows.emplace_back("a code nobody owns", build([](BzBlock& b) { b.symbols = {0, unassigned}; }));
    rows.emplace_back("wrong block magic", build([](BzBlock& b) { b.magic = 0x314159265358; }));
    rows.emplace_back("block magic of the end", build([](BzBlock& b) { b.magic = bzEndMagic; }));
    rows.emplace_back("origin at the block size", build([](BzBlock& b) { b.origPtr = 1; }));
    rows.emplace_back("origin far beyond the block", build([](BzBlock& b) { b.origPtr = 0xffffff; }));
    rows.emplace_back("wrong block CRC", build([](BzBlock& b) { b.crc = bzCrc("a") ^ 1; }));
    rows.emplace_back("wrong block CRC, all bits", build([](BzBlock& b) { b.crc = ~bzCrc("a"); }));
    rows.emplace_back("four equal bytes and no count", build([](BzBlock& b) {
        b.output = "aaaa";
        b.symbols = runSymbols(4);
        b.symbols.push_back(2);
    }));
    rows.emplace_back("run length digits overflow", build([](BzBlock& b) {
        b.symbols = repeated(1, 30);
        b.symbols.push_back(2);
    }));
    rows.emplace_back("more symbols than selectors", build([](BzBlock& b) {
        b.used = {'a', 'b'};
        b.symbols = repeated(2, 60);
        b.symbols.push_back(3);
    }));
    rows.emplace_back("block longer than the level allows", build([](BzBlock& b) {
        b.used = {'a', 'b'};
        b.selectors = std::vector<unsigned>(2001, 0);
        b.symbols = repeated(2, 100001);
        b.symbols.push_back(3);
    }, 1));
    rows.emplace_back("run longer than the level allows", build([](BzBlock& b) {
        b.symbols = runSymbols(100001);
        b.symbols.push_back(2);
    }, 1));
    rows.emplace_back("wrong stream CRC", bzStream(9, {BzBlock{}}, {.crc = bzCrc("a") ^ 1}));
    rows.emplace_back("wrong end magic", bzStream(9, {BzBlock{}}, {.magic = bzEndMagic + 1}));
    rows.emplace_back("second block magic is wrong", bzStream(9, {BzBlock{}, BzBlock{.magic = 1}}));
    for (const auto& [name, stream] : rows) CHECK_AT(decode(stream).outcome == BzipOutcome::corrupt, name);

    const auto cut = bzStream(9, {BzBlock{}}, {.write = false});
    CHECK(decode(cut).outcome == BzipOutcome::truncated);
    const auto endless = bzStream(9, {BzBlock{.symbols = {0}}}, {.write = false});   // no end-of-block symbol, input ends inside the block
    CHECK(decode(endless).outcome == BzipOutcome::truncated);
}
EVE_TEST(stream_bzip2_runs_may_fill_a_whole_block_but_not_more) {
    BzBlock full;
    full.output = std::string(2020000, 'a');   // 100000 bytes of block: 20000 times "aaaa" plus a count of 97
    full.symbols = runSymbols(100000);
    full.symbols.push_back(2);
    auto result = decode(bzStream(1, {full}));
    CHECK(result.outcome == BzipOutcome::finished && result.data.size() == 2020000);
    CHECK(std::ranges::all_of(result.data, [](std::byte b) { return b == std::byte{'a'}; }));
    CHECK(result.largest <= 64 * 1024 && result.calls >= 31);

    BzBlock over;
    over.output = std::string(2020001, 'a');
    over.symbols = runSymbols(100001);
    over.symbols.push_back(2);
    CHECK(decode(bzStream(1, {over})).outcome == BzipOutcome::corrupt);
    result = decode(bzStream(2, {over}));   // one level up, the same run fits
    CHECK(result.outcome == BzipOutcome::finished && result.data.size() == 2020001);

    BzBlock block = bwtBomb(20000);   // 100000 entries, the largest block of level 1
    block.crc.reset();
    block.output = std::string(259 * 20000, '\0');
    result = decode(bzStream(1, {block}));
    CHECK(result.outcome == BzipOutcome::finished && result.data.size() == block.output.size());
    CHECK(allZero(result.data) && result.info.blocks == 1);
}
EVE_TEST(stream_bzip2_bombs_and_budgets_stop_the_decoder) {
    const auto bomb = bzStream(9, {bwtBomb(180000)});   // 46.6 MB out of a few dozen bytes
    CHECK(bomb.size() < 100);
    const auto start = Clock::now();
    auto result = decode(bomb, MiB);
    CHECK(result.outcome == BzipOutcome::budget && result.data.size() == MiB && allZero(result.data));
    CHECK(result.largest <= 64 * 1024);
    result = decode(bomb, 0);
    CHECK(result.outcome == BzipOutcome::budget && result.data.empty());
    result = decode(bomb, uint64_t(1) << 32, 64 * 1024, 3);
    CHECK(result.outcome == BzipOutcome::stopped && result.data.size() == 3 * 64 * 1024);
    CHECK(secondsSince(start) < 5.0);

    const auto empty = unpack(bzEmpty);
    Buffer many;
    for (int i = 0; i < 50000; ++i) append(many, empty);
    const auto manyStart = Clock::now();
    result = decode(many);
    CHECK(result.outcome == BzipOutcome::finished && result.info.streams == 50000 && result.data.empty());
    CHECK(secondsSince(manyStart) < 5.0);

    const auto packed = unpack(bzText);
    const auto text = textPayload();
    result = decode(packed, text.size());
    CHECK(result.outcome == BzipOutcome::finished && str(result.data) == text);
    result = decode(packed, text.size() - 1);
    CHECK(result.outcome == BzipOutcome::budget && str(result.data) == text.substr(0, text.size() - 1));
    CHECK(result.info.output == text.size() - 1);
    result = decode(packed, 1);
    CHECK(result.outcome == BzipOutcome::budget && str(result.data) == text.substr(0, 1));
    result = decode(packed, 0);
    CHECK(result.outcome == BzipOutcome::budget && result.data.empty());
    CHECK(decode(unpack(bzEmpty), 0).outcome == BzipOutcome::finished);

    const auto repeat = unpack(bzRepeat);
    result = decode(repeat, uint64_t(1) << 32, 64 * 1024, 1);
    CHECK(result.outcome == BzipOutcome::stopped && result.calls == 1 && result.data.size() == 64 * 1024);
    CHECK(result.info.output == result.data.size());
    result = decode(repeat, uint64_t(1) << 32, 64 * 1024, 2);
    CHECK(result.outcome == BzipOutcome::stopped && result.data.size() == 128 * 1024);
    result = decode(packed, uint64_t(1) << 32, 64 * 1024, 1);   // the sink is called at least once per block
    CHECK(result.outcome == BzipOutcome::stopped && result.calls == 1);
}
EVE_TEST(stream_bzip2_detects_damage) {
    const auto packed = unpack(bzText);
    for (size_t at = 10; at < 14; ++at) {   // the block CRC follows the 4-byte header and the 6-byte magic
        auto damaged = packed;
        damaged[at] ^= std::byte{1};
        CHECK_AT(decode(damaged).outcome == BzipOutcome::corrupt, at);
    }
    auto damaged = packed;
    damaged[damaged.size() - 3] ^= std::byte{0xff};   // wholly inside the stream CRC
    CHECK(decode(damaged).outcome == BzipOutcome::corrupt);
    for (const size_t at : {size_t(16), size_t(40), packed.size() / 2, packed.size() - 9}) {
        damaged = packed;
        damaged[at] ^= std::byte{0x10};
        CHECK_AT(decode(damaged).outcome != BzipOutcome::finished, at);
    }
    struct Sample {
        std::string_view name, packed;
        std::string original;
    };
    const std::vector<Sample> samples{{"tar", bzTar, str(tarFixture())},
                                      {"blocks", bzBlocks, blocksPayload()},
                                      {"two blocks", bzBlocksTwo, repeatPayload().substr(0, 30000) + textPayload()},
                                      {"repeat", bzRepeat, repeatPayload()}};
    size_t detected = 0, flips = 0;
    for (const auto& sample : samples) {
        const auto whole = unpack(sample.packed);
        for (size_t i = 1; i < 16; ++i) {
            damaged = whole;
            damaged[whole.size() * i / 16] ^= std::byte{0x04};
            const auto result = decode(damaged);
            ++flips;
            if (result.outcome != BzipOutcome::finished) ++detected;
            // a table that no selector uses can absorb a flip; whatever is accepted must still be the original
            else CHECK_AT(str(result.data) == sample.original, std::format("{} {}/16", sample.name, i));
        }
    }
    CHECK(detected * 10 >= flips * 9);
}
EVE_TEST(stream_bzip2_reports_truncation_bad_headers_and_trailing_bytes) {
    const auto text = textPayload();
    struct Row {
        std::string_view name, packed;
        std::string expected;
    };
    const std::vector<Row> rows{{"text", bzText, text},
                                {"binary", bzBinary, noise(1500)},
                                {"repeat", bzRepeat, repeatPayload()},
                                {"blocks", bzBlocks, blocksPayload()},
                                {"two blocks", bzBlocksTwo, repeatPayload().substr(0, 30000) + text}};
    for (const auto& row : rows) {
        const auto whole = unpack(row.packed);
        for (size_t i = 0; i < 16; ++i) {
            const auto result = decode(sixteenth(whole, i));
            CHECK_AT(result.outcome == BzipOutcome::truncated, std::format("{} {}/16", row.name, i));
            CHECK_AT(startsWith(bytes(row.expected), result.data), std::format("{} {}/16", row.name, i));
        }
    }
    const auto tar = unpack(bzTar);
    for (size_t i = 0; i < 16; ++i) CHECK_AT(decode(sixteenth(tar, i)).outcome == BzipOutcome::truncated, i);

    const auto multi = unpack(bzMulti);   // the second stream starts at its own BZh1 header
    const auto boundary = static_cast<size_t>(std::ranges::search(multi, bytes("BZh1")).begin() - multi.begin());
    auto result = decode(Bytes(multi).first(boundary));
    CHECK(result.outcome == BzipOutcome::finished && str(result.data) == "first stream\n" && result.info.streams == 1);
    result = decode(Bytes(multi).first(boundary + 12));
    CHECK(result.outcome == BzipOutcome::truncated && str(result.data) == "first stream\n");

    CHECK(decode(Bytes{}).outcome == BzipOutcome::truncated);
    for (const char* cut : {"B", "BZ", "BZh", "BZh9"}) CHECK_AT(decode(bytes(cut)).outcome == BzipOutcome::truncated, cut);
    for (const char* bad : {"BZh0", "BZh:", "BZx9", "bzh9", "hello, world", "\x28\xb5\x2f\xfd\x00\x00\x00\x00"})
        CHECK_AT(decode(bytes(bad)).outcome == BzipOutcome::corrupt, bad);
    CHECK(decode(bytes("BZh9\x31\x41\x59\x26\x53\x59")).outcome == BzipOutcome::truncated);   // nothing after the magic

    const auto packed = unpack(bzText);
    for (const auto& tail : {buffer("garbage"), buffer("BZh"), buffer("BZx9 and more"), Buffer(2000, std::byte{0}),
                             buffer("\n")}) {
        const auto joined = decode(join({packed, tail}));
        CHECK(joined.outcome == BzipOutcome::finished && joined.info.trailing && str(joined.data) == text);
        CHECK(joined.info.streams == 1);
    }
    CHECK(decode(join({packed, buffer("BZh9")})).outcome == BzipOutcome::truncated);   // a second stream that never starts
    CHECK(decode(join({packed, packed})).info.streams == 2);
    CHECK(decode(join({packed, packed, buffer("xyz")})).info.trailing);
}
EVE_TEST(stream_bzip2_survives_random_damage_and_random_structures) {
    struct Sample {
        Buffer packed;
        std::string original;
    };
    std::vector<Sample> samples;
    const auto add = [&](std::string_view packed, std::string original) { samples.push_back({unpack(packed), std::move(original)}); };
    add(bzText, textPayload());
    add(bzTextLevel1, textPayload());
    add(bzBinary, noise(1500));
    add(bzRepeat, repeatPayload());
    add(bzFrench, frenchPayload());
    add(bzMulti, "first stream\nsecond stream\n");
    add(bzBlocks, blocksPayload());
    add(bzBlocksTwo, repeatPayload().substr(0, 30000) + textPayload());
    add(bzRandomised, textPayload().substr(0, 1200));
    samples.push_back({unpack(bzTar), str(tarFixture())});

    std::mt19937 rng(20240229);
    const auto run = [&](const Buffer& input, const std::string* original, int round) {
        const auto start = Clock::now();
        const auto result = decode(input, 4 * MiB, 1 + rng() % 300);
        CHECK_AT(secondsSince(start) < 3.0, round);
        CHECK_AT(result.largest <= 64 * 1024 && result.data.size() <= 4 * MiB, round);
        CHECK_AT(result.info.output == result.data.size(), round);
        // every block is CRC-checked, so what was emitted before a failure is a prefix of the truth unless the input was
        // rewritten into another valid stream; the mutations keep the CRCs, so that is a prefix test on the survivors
        if (original && result.outcome == BzipOutcome::finished) CHECK_AT(startsWith(bytes(*original), result.data), round);
    };
    for (int round = 0; round < 1500; ++round) {
        const auto& sample = samples[static_cast<size_t>(round) % samples.size()];
        run(mutate(sample.packed, rng), &sample.original, round);
    }
    for (int round = 0; round < 500; ++round) {   // well-formed descriptions with random contents
        BzBlock block;
        block.used.clear();
        for (unsigned value = 0; value < 256; ++value)
            if (rng() % 7 == 0) block.used.push_back(value);
        if (block.used.empty()) block.used = {'x'};
        const auto alphabet = static_cast<unsigned>(block.used.size()) + 2;
        block.groups = 1 + rng() % 7;
        block.selectors.assign(size_t(rng() % 5), 0u);
        for (auto& selector : block.selectors) selector = rng() % (block.groups + 1);
        const unsigned base = std::bit_width(alphabet - 1);
        block.lengths.assign(alphabet, 0u);
        for (auto& length : block.lengths) {
            const unsigned jitter = rng() % 3, shrink = rng() % 5 == 0 ? 1 : 0;
            length = std::max(1u, base + jitter - shrink);
        }
        block.symbols.assign(size_t(1 + rng() % 150), 0u);
        for (auto& symbol : block.symbols) symbol = rng() % alphabet;
        if (rng() % 10) block.symbols.push_back(alphabet - 1);
        block.origPtr = rng() % 200;
        block.crc = static_cast<uint32_t>(rng());
        run(bzStream(1 + rng() % 9, {block, block}), nullptr, round);
    }
}

// ---- payload sniffing ----------------------------------------------------------------------------------------------------
namespace {
Buffer portableExecutable() {
    Buffer out(0x100, std::byte{0});
    out[0] = std::byte{'M'};
    out[1] = std::byte{'Z'};
    put(out, 0x3c, 0x80);
    std::memcpy(out.data() + 0x80, "PE\0\0", 4);
    return out;
}
Content sniff(std::string_view head) { return stream::sniffContent(bytes(head)); }
std::string utf16le(std::u16string_view text, bool bom = true) {
    std::string out = bom ? "\xff\xfe" : "";
    for (const auto unit : text) {
        out += static_cast<char>(unit & 255);
        out += static_cast<char>(unit >> 8);
    }
    return out;
}
using Lines = std::vector<std::string>;
Lines linesOf(std::string_view text, Content kind = Content::ascii, size_t count = 20, size_t width = 200) {
    return stream::textLines(bytes(text), kind, count, width);
}
}

EVE_TEST(stream_sniff_recognises_formats_by_their_magic) {
    const std::vector<std::pair<Content, Buffer>> rows{
        {Content::png, solidPng(4, 4, 0x336699)},
        {Content::jpeg, solidJpeg(8, 8)},
        {Content::gif, buffer("GIF87a\x01\0\x01\0"sv)},
        {Content::gif, buffer("GIF89a\x01\0\x01\0"sv)},
        {Content::pdf, buffer("%PDF-1.7\n%\xe2\xe3\xcf\xd3\n")},
        {Content::zip, packZip({{"a.txt", "hello"}})},
        {Content::zip, buffer("PK\x05\x06\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0"sv)},
        {Content::gzip, gzip("hello")},
        {Content::bzip2, unpack(bzText)},
        {Content::bzip2, unpack(bzEmpty)},
        {Content::xz, buffer("\xfd""7zXZ\0\0\x04\xe6\xd6\xb4\x46"sv)},
        {Content::zstd, unpack(zsText)},
        {Content::zstd, zSkippable(0, 0)},
        {Content::sevenZip, buffer("7z\xbc\xaf\x27\x1c\0\x04"sv)},
        {Content::rar, buffer("Rar!\x1a\x07\x01\0"sv)},
        {Content::sqlite, buffer("SQLite format 3\0\x10\0\x01\x01"sv)},
        {Content::elf, buffer("\x7f""ELF\x02\x01\x01\0"sv)},
        {Content::pe, portableExecutable()},
        {Content::webp, buffer("RIFF\x24\0\0\0WEBPVP8 "sv)},
        {Content::pcap, buffer("\xd4\xc3\xb2\xa1\x02\0\x04\0"sv)},
        {Content::pcap, buffer("\xa1\xb2\xc3\xd4\0\x02\0\x04"sv)},
        {Content::pcap, buffer("\x0a\x0d\x0d\x0a\x1c\0\0\0"sv)},
    };
    for (size_t i = 0; i < rows.size(); ++i) {
        const auto& [kind, data] = rows[i];
        CHECK_AT(stream::sniffContent(data) == kind, i);
        if (kind != Content::pe) CHECK_AT(stream::sniffContent(Bytes(data).first(std::min<size_t>(data.size(), 16))) == kind, i);
    }
}
EVE_TEST(stream_sniff_does_not_take_near_misses_for_magic) {
    CHECK(sniff("GIF88a") == Content::ascii);
    CHECK(sniff("MZ") == Content::ascii);
    CHECK(sniff("RIFF\x24\0\0\0WAVEfmt "sv) == Content::binary);
    CHECK(sniff("PK\x03\x05") == Content::binary);
    CHECK(sniff("BZh9 is the start of a bzip2 stream") == Content::ascii);
    CHECK(sniff("BZh9\x31\x41\x59\x26\x53\x58") != Content::bzip2);
    CHECK(sniff("%PDF") == Content::ascii);
    auto notPe = portableExecutable();
    notPe[0x80] = std::byte{'X'};
    CHECK(stream::sniffContent(notPe) == Content::binary);
    put(notPe, 0x3c, 0xffffff00);   // a header offset beyond the data
    CHECK(stream::sniffContent(notPe) == Content::binary);
    CHECK(stream::sniffContent(Bytes(portableExecutable()).first(0x30)) == Content::binary);
}
EVE_TEST(stream_sniff_tells_text_from_binary) {
    struct Row {
        std::string_view name;
        std::string head;
        Content kind;
    };
    const std::vector<Row> rows{
        {"empty", "", Content::empty},
        {"a newline", "\n", Content::ascii},
        {"ascii", "plain words\nand more\n", Content::ascii},
        {"utf8", "caf\xc3\xa9 au lait\n", Content::utf8},
        {"latin 1", "caf\xe9 au lait\n", Content::latin},
        {"utf8 with a byte order mark", "\xef\xbb\xbf" "caf\xc3\xa9\n", Content::utf8},
        {"ascii with a byte order mark", "\xef\xbb\xbf" "hello\n", Content::ascii},
        {"utf16 little endian", utf16le(u"hi\n"), Content::utf16},
        {"utf16 big endian", std::string("\xfe\xff\0h\0i", 6), Content::utf16},
        {"utf32 little endian", std::string("\xff\xfe\0\0h\0\0\0", 8), Content::binary},
        {"a NUL byte", std::string("abc\0def", 7), Content::binary},
        {"one control in a hundred", std::string(99, 'a') + "\x01", Content::ascii},
        {"two controls in a hundred", std::string(98, 'a') + "\x01\x02", Content::binary},
        {"DEL counts as a control", std::string(98, 'a') + "\x7f\x7f", Content::binary},
        {"usual whitespace and escapes", "a\tb\r\nc\x0c\x1b[0m\x07\x08 d", Content::ascii},
        {"a lone continuation byte", "abc\x80 def", Content::latin},
        {"overlong utf8", "a\xc0\xaf b", Content::latin},
        {"surrogate in utf8", "a\xed\xa0\x80 b", Content::latin},
        {"beyond U+10FFFF", "a\xf4\x90\x80\x80 b", Content::latin},
        {"four-byte utf8", "emoji \xf0\x9f\x98\x80\n", Content::utf8},
        {"a cut utf8 tail", "caf\xc3\xa9 au lait \xe2\x82", Content::utf8},
        {"a cut tail that hides the only accent", "abc\xc3", Content::ascii},
        {"noise", noise(512), Content::binary},
    };
    for (const auto& row : rows) CHECK_AT(sniff(row.head) == row.kind, row.name);
}
EVE_TEST(stream_sniff_refines_text_into_json_xml_and_html) {
    const std::vector<std::pair<std::string_view, Content>> rows{
        {"{\"a\": 1}", Content::json},
        {"  \n{ \"a\": [1, 2] }", Content::json},
        {"{}", Content::json},
        {"[]", Content::json},
        {"[1, 2, 3]", Content::json},
        {"[-1.5e+3, 2]", Content::json},
        {"[true, false]", Content::json},
        {"[null]", Content::json},
        {"[12]\n", Content::json},
        {"[\"a\"]", Content::json},
        {"[{\"a\":1}]", Content::json},
        {"[[1]]", Content::json},
        {"[2024-01-01 12:00:00] INFO started", Content::ascii},
        {"[INFO] started", Content::ascii},
        {"[12] items", Content::ascii},
        {"[true] story", Content::ascii},
        {"{ braces in prose }", Content::ascii},
        {"{", Content::ascii},
        {"[", Content::ascii},
        {"[1 2]", Content::ascii},
        {"[1.]", Content::ascii},
        {"<?xml version=\"1.0\"?><a/>", Content::xml},
        {"\n\t<?XML version", Content::xml},
        {"\xef\xbb\xbf<?xml version=\"1.0\"?>", Content::xml},
        {"<!DOCTYPE html><html>", Content::html},
        {"<!doctype HTML>", Content::html},
        {"<html lang=fr>", Content::html},
        {"<HTML>", Content::html},
        {"<div>text</div>", Content::ascii},
        {"<a href>", Content::ascii},
    };
    for (const auto& [head, kind] : rows) CHECK_AT(sniff(head) == kind, head);
    CHECK(sniff("<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<r>caf\xc3\xa9</r>") == Content::xml);
    CHECK(sniff("{\"name\": \"caf\xc3\xa9\"}") == Content::json);
}
EVE_TEST(stream_sniff_names_every_kind_in_english_and_french) {
    const auto french = take(Language::parse("fr"));
    std::set<std::wstring> seen;
    for (auto value = static_cast<int>(Content::empty); value <= static_cast<int>(Content::binary); ++value) {
        const auto kind = static_cast<Content>(value);
        const std::wstring name(stream::contentName(kind));
        CHECK_AT(!name.empty() && seen.insert(name).second, value);
        CHECK_AT(stream::isText(kind) == (kind >= Content::ascii && kind <= Content::json), value);
        CHECK_AT(french.text(name) != name, narrow(name));
    }
    CHECK(seen.size() == static_cast<size_t>(Content::binary) + 1);
    CHECK(!stream::isText(Content::empty) && !stream::isText(Content::png) && !stream::isText(Content::binary));
    CHECK(stream::isText(Content::ascii) && stream::isText(Content::utf16) && stream::isText(Content::json));
}
EVE_TEST(stream_text_lines_are_cut_cleaned_and_counted) {
    CHECK((linesOf("a\nb\n") == Lines{"a", "b"}));
    CHECK((linesOf("a\r\nb\rc\nd") == Lines{"a", "b", "c", "d"}));
    CHECK((linesOf("a\n\nb") == Lines{"a", "", "b"}));
    CHECK(linesOf("a\r") == Lines{"a"});
    CHECK(linesOf("").empty());
    CHECK(linesOf("\x1b[31mred\x1b[0m plain\x1b[1;32m!\n") == Lines{"red plain!"});
    CHECK(linesOf("a\tb\n") == Lines{"a    b"});

    std::string many;
    for (int i = 0; i < 100; ++i) many += std::format("{}\n", i);
    auto lines = linesOf(many);
    CHECK(lines.size() == 20 && lines.front() == "0" && lines.back() == "19");
    CHECK((linesOf(many, Content::ascii, 3) == Lines{"0", "1", "2"}));
    CHECK(linesOf(many, Content::ascii, 0).empty());

    lines = linesOf(std::string(500, 'x') + "\nnext\n");
    CHECK(lines.size() == 2 && lines[0] == std::string(200, 'x') && lines[1] == "next");
    std::string accents, euros;
    for (int i = 0; i < 300; ++i) accents += "\xc3\xa9";
    for (int i = 0; i < 10; ++i) euros += "\xe2\x82\xac";
    CHECK(linesOf(accents, Content::utf8, 20, 15) == Lines{accents.substr(0, 14)});
    CHECK(linesOf(euros, Content::utf8, 20, 10) == Lines{euros.substr(0, 9)});
    CHECK(linesOf(euros, Content::utf8, 20, 9) == Lines{euros.substr(0, 9)});

    CHECK(linesOf("\xef\xbb\xbfhi\n", Content::utf8) == Lines{"hi"});
    CHECK(linesOf("caf\xe9\n", Content::latin) == Lines{"caf\xe9"});
    CHECK((linesOf(utf16le(u"h\u00e9llo\nw\u00f6rld\r\n"), Content::utf16) == Lines{"h\xc3\xa9llo", "w\xc3\xb6rld"}));
    CHECK(linesOf(std::string("\xfe\xff\0o\0k", 6), Content::utf16) == Lines{"ok"});
}

// ---- the handler: one pass over the stream serves the tree, the card, the thumbnail and the properties ---------------
namespace {
struct Shown {
    Document doc;
    CardSpec card;
    Properties properties;
};
Shown show(std::string_view ext, Bytes packed, bool french = false) {
    Shown shown{french ? openFrench(std::string(ext), packed) : openEnglish(std::string(ext), packed), {}, {}};
    shown.card = take(stream::streamCard(shown.doc));
    shown.properties = take(shown.doc.handler->read_properties(shown.doc));
    return shown;
}
bool accepts(std::string_view ext, Bytes packed) {
    auto input = IByteStream::fromMemory(packed);
    return input && HandlerRegistry{}.open(std::string(ext), *input).has_value();
}
std::string valueOf(const CardSpec& card, std::wstring_view label) {
    for (const auto& row : card.rows)
        if (row.label == label) return narrow(row.value);
    return "<none>";
}
std::string detailOf(const Properties& properties, std::wstring_view label) {
    for (const auto& [name, value] : properties.details)
        if (name == label) return narrow(value);
    return "<none>";
}
// The labels above the numbered lines of a card.
std::vector<std::string> labelsOf(const CardSpec& card) {
    std::vector<std::string> labels;
    for (const auto& row : card.rows) {
        if (row.label.empty() && row.value.empty()) break;
        labels.push_back(narrow(row.label));
    }
    return labels;
}
// The numbered lines of a card: what follows its blank row.
std::vector<std::string> shownLines(const CardSpec& card) {
    std::vector<std::string> lines;
    bool inside = false;
    for (const auto& row : card.rows) {
        if (inside) lines.push_back(narrow(row.value));
        inside = inside || (row.label.empty() && row.value.empty());
    }
    return lines;
}
// What a card should show of a text payload: its first 20 lines, tabs as four spaces, cut after 200 bytes.
std::vector<std::string> expectedLines(std::string_view payload) {
    std::vector<std::string> lines;
    size_t from = 0;
    while (from < payload.size() && lines.size() < 20) {
        const auto end = std::min(payload.find('\n', from), payload.size());
        std::string line(payload.substr(from, end - from));
        for (auto tab = line.find('\t'); tab != line.npos; tab = line.find('\t')) line.replace(tab, 1, "    ");
        lines.push_back(line.substr(0, 200));
        from = end + 1;
    }
    return lines;
}
const archive::Node* nodeAt(const archive::Listing& listing, std::string_view path) {
    const archive::Node* node = &listing.root;
    for (size_t from = 0; node && from <= path.size();) {
        const auto slash = path.find('/', from);
        const auto found = node->kids.find(widen(path.substr(from, slash == path.npos ? path.npos : slash - from)));
        node = found == node->kids.end() ? nullptr : found->second.get();
        from = slash == path.npos ? path.size() + 1 : slash + 1;
    }
    return node;
}
std::string sizeIn(uint64_t bytes, bool french = false) {
    return narrow(sizeText(bytes, take(Language::parse(french ? "fr" : "en"))));
}
// A tar of `count` empty files spread over 30 folders (31 folders with the common parent), terminated.
std::string manyEntries(size_t count = 3000) {
    Buffer tar;
    for (size_t i = 0; i < count; ++i) append(tar, tarBlock(std::format("big/d{:02}/f{:04}.txt", i % 30, i), 0, '0'));
    tar.resize(tar.size() + 1024);
    return str(tar);
}
}

EVE_TEST(stream_handler_checks_the_content_against_the_extension) {
    const HandlerRegistry registry;
    CHECK(compressedStream().name() == "CompressedStreamHandler" && compressedStream().range_read());
    for (const auto ext : {".bz2", ".tbz2", ".zst", ".tzst", ".BZ2", ".Tbz2", ".ZST", ".TZst"})
        CHECK_AT(registry.lookup(ext) == &compressedStream() && HandlerRegistry::previewOnly(ext), ext);

    const auto packedBz = unpack(bzText), packedZs = unpack(zsText);
    for (const auto ext : {".bz2", ".tbz2", ".BZ2"}) CHECK_AT(accepts(ext, packedBz) && !accepts(ext, packedZs), ext);
    for (const auto ext : {".zst", ".tzst", ".ZST"}) CHECK_AT(accepts(ext, packedZs) && !accepts(ext, packedBz), ext);

    const std::vector<std::pair<std::string, Buffer>> notBzip2{
        {"one byte", buffer("B")},
        {"header only", buffer("BZh9")},
        {"nine bytes", buffer("BZh91AY&S")},
        {"level 0", buffer("BZh01AY&SY")},
        {"level after 9", buffer("BZh:1AY&SY")},
        {"near block magic", buffer("BZh91AY&SX")},
        {"lower case", buffer("bzh91AY&SY")},
        {"text", buffer("plain text that is not bzip2 at all")},
        {"gzip", gzip("hello")},
        {"png", solidPng(4, 4, 0x336699)},
        {"zstd", unpack(zsText)},
        {"zeros", Buffer(100, std::byte{0})},
    };
    for (const auto& [name, data] : notBzip2)
        for (const auto ext : {".bz2", ".tbz2"}) CHECK_AT(!accepts(ext, data), name + ext);
    for (char level = '1'; level <= '9'; ++level) {
        const auto data = buffer(std::string("BZh") + level + "1AY&SY");
        CHECK_AT(accepts(".bz2", data) && accepts(".tbz2", data), level);
    }
    CHECK(accepts(".bz2", unpack(bzEmpty)));   // a stream without blocks carries the end-of-stream magic instead

    const std::vector<std::pair<std::string, Buffer>> notZstd{
        {"three bytes", buffer("\x28\xb5\x2f"sv)},
        {"near magic", buffer("\x28\xb5\x2f\xfc"sv)},
        {"legacy magic", buffer("\x27\xb5\x2f\xfd"sv)},
        {"below the skippable range", buffer("\x4f\x2a\x4d\x18"sv)},
        {"above the skippable range", buffer("\x60\x2a\x4d\x18"sv)},
        {"wrong skippable magic", buffer("\x50\x2a\x4d\x19"sv)},
        {"text", buffer("plain text that is not Zstandard at all")},
        {"bzip2", unpack(bzText)},
        {"gzip", gzip("hello")},
        {"zeros", Buffer(100, std::byte{0})},
    };
    for (const auto& [name, data] : notZstd)
        for (const auto ext : {".zst", ".tzst"}) CHECK_AT(!accepts(ext, data), name + ext);
    for (unsigned nibble = 0; nibble < 16; ++nibble)
        CHECK_AT(accepts(".zst", zSkippable(nibble, 0)) && accepts(".tzst", zSkippable(nibble, 7)), nibble);
    CHECK(accepts(".zst", zStored("", 0)));
}

EVE_TEST(stream_tar_payloads_become_folder_trees) {
    struct Row {
        std::string ext;
        Buffer packed;
        std::string format;
    };
    const std::string bz = "TAR + bzip2 (level 9)", zs = "TAR + Zstandard (window 7.5 KiB, checksum)";
    std::vector<Row> rows;
    rows.push_back({".bz2", unpack(bzTar), bz});
    rows.push_back({".tbz2", unpack(bzTar), bz});
    rows.push_back({".bz2", unpack(bzTarTwoStreams), bz});
    rows.push_back({".zst", unpack(zsTar), zs});
    rows.push_back({".tzst", unpack(zsTar), zs});
    const std::vector<std::pair<std::string_view, uint64_t>> files{{"project/readme.txt", 6},
                                                                  {"project/src/main.cpp", 25},
                                                                  {"project/src/data.bin", 700},
                                                                  {"project/docs/guide.md", 160},
                                                                  {"project/caf\xc3\xa9.txt", 8}};
    for (const auto& row : rows) {
        const auto& ext = row.ext;
        const auto shown = show(ext, row.packed);
        const auto listing = take(stream::streamListing(shown.doc));
        CHECK_AT(listing != nullptr, ext);
        CHECK_AT(listing->files == 5 && listing->folders == 3 && listing->bytes == 899 && listing->note.empty(), ext);
        for (const auto& [path, size] : files) {
            const auto* node = nodeAt(*listing, path);
            CHECK_AT(node && !node->folder && node->size == size, path);
        }
        for (const auto path : {"project", "project/src", "project/docs"}) {
            const auto* node = nodeAt(*listing, path);
            CHECK_AT(node && node->folder, path);
        }
        CHECK_AT(nodeAt(*listing, "project/missing.txt") == nullptr && nodeAt(*listing, "readme.txt") == nullptr, ext);

        const auto& properties = shown.properties;
        CHECK_AT(properties.comment == L"5 files | 3 folders | 899 B", ext);
        CHECK_AT(properties.files == 5 && properties.folders == 3 && properties.bytes == 899, ext);
        CHECK_AT(!properties.details.empty() && properties.details.front().first == L"Compressed size", ext);
        CHECK_AT(detailOf(properties, L"Compressed size") == sizeIn(row.packed.size()), ext);
        CHECK_AT(detailOf(properties, L"Format") == row.format && detailOf(properties, L"Note") == "<none>", ext);

        for (const UINT side : {32u, 64u, 96u, 256u, 512u}) validate(take(shown.doc.handler->render_thumbnail(shown.doc, side)), side);
        validate(take(shown.doc.handler->render_preview(shown.doc, 512)), 512);
    }
}

EVE_TEST(stream_a_tar_extension_without_a_tar_inside_still_gets_a_card) {
    const std::vector<std::tuple<std::string, std::string, Buffer>> rows{{".tbz2", ".bz2", unpack(bzText)},
                                                                        {".tzst", ".zst", unpack(zsText)}};
    for (const auto& [named, plain, packed] : rows) {
        const auto asTar = show(named, packed), asPlain = show(plain, packed);
        CHECK_AT(take(stream::streamListing(asTar.doc)) == nullptr, named);
        CHECK_AT(valueOf(asTar.card, L"Content") == "ASCII text" && shownLines(asTar.card).size() == 20, named);
        CHECK_AT(asTar.card.rows.size() == asPlain.card.rows.size() && shownLines(asTar.card) == shownLines(asPlain.card), named);
        CHECK_AT(asTar.properties.comment == asPlain.properties.comment, named);
    }
    const auto notATar = show(".tzst", zStored(std::string(2000, 'x')));   // long enough to be judged, and it fails the checksum
    CHECK(take(stream::streamListing(notATar.doc)) == nullptr);
    CHECK(valueOf(notATar.card, L"Content") == "ASCII text" && valueOf(notATar.card, L"Unpacked") == sizeIn(2000));

    for (const auto& [ext, packed] : {std::pair<std::string, Buffer>{".tbz2", unpack(bzEmpty)}, {".tzst", zStored("", 0)}}) {
        const auto nothing = show(ext, packed);   // less than one tar block came out
        CHECK_AT(take(stream::streamListing(nothing.doc)) == nullptr, ext);
        CHECK_AT(valueOf(nothing.card, L"Content") == "Empty" && valueOf(nothing.card, L"Unpacked") == "0 B", ext);
    }

    const auto emptyTar = unpack(bzEmptyTar);   // only the two zero blocks that end an archive
    const auto asTar = show(".tbz2", emptyTar);
    const auto listing = take(stream::streamListing(asTar.doc));
    CHECK(listing && listing->files == 0 && listing->folders == 0 && listing->note.empty());
    CHECK(asTar.properties.comment == L"0 files | 0 folders | 0 B");
    const auto asBzip2 = show(".bz2", emptyTar);   // without the extension it is 1 KiB of zeros
    CHECK(take(stream::streamListing(asBzip2.doc)) == nullptr);
    CHECK(valueOf(asBzip2.card, L"Content") == "Binary data" && valueOf(asBzip2.card, L"Unpacked") == sizeIn(1024));
}

EVE_TEST(stream_scrolling_covers_three_thousand_entries) {
    const auto packed = zStored(manyEntries());
    auto doc = openEnglish(".zst", packed);
    const auto properties = take(doc.handler->read_properties(doc));
    CHECK(properties.files == 3000 && properties.folders == 31 && properties.bytes == 0);
    CHECK(properties.comment == L"3000 files | 31 folders | 0 B");
    const auto cache = doc.cache;
    CHECK(cache);

    const auto top = take(doc.handler->render_preview_page(doc, 512, 0));
    validate(top.bitmap, 512);
    CHECK(top.first == 0 && top.visible >= 10 && top.visible < 100 && top.total == 3031);
    const auto middle = take(doc.handler->render_preview_page(doc, 512, 1000));
    validate(middle.bitmap, 512);
    CHECK(middle.first == 1000 && middle.visible == top.visible && middle.total == 3031);
    CHECK(std::memcmp(top.bitmap.bits, middle.bitmap.bits, size_t(top.bitmap.width) * top.bitmap.height * 4) != 0);
    const auto past = take(doc.handler->render_preview_page(doc, 512, size_t(1) << 40));   // clamped to the last page
    CHECK(past.first + past.visible == past.total && past.first > 2900 && past.total == 3031);
    CHECK(doc.cache == cache);   // the listing was built once for the properties and every page

    const auto compact = take(doc.handler->render_preview_page(doc, 128, 500));
    validate(compact.bitmap, 128);
    CHECK(compact.first == 500 && compact.visible < top.visible && compact.total == 3031);
}

EVE_TEST(stream_truncated_archives_list_what_was_decoded) {
    const std::wstring incomplete = L"Partial listing: the file is incomplete";

    // Zstandard streams its raw blocks, so the tree grows with the file: one empty entry per 512 decoded bytes.
    const auto many = zStored(manyEntries());
    size_t previous = 0;
    for (const size_t i : {size_t(1), size_t(2), size_t(4), size_t(8), size_t(12), size_t(15)}) {
        const auto cut = sixteenth(many, i);
        const auto shown = show(".zst", cut);
        const auto listing = take(stream::streamListing(shown.doc));
        CHECK_AT(listing && listing->note == incomplete && listing->folders == 31, i);
        CHECK_AT(listing->files > previous && listing->files <= cut.size() / 512 && listing->files + 3 >= cut.size() / 512, i);
        CHECK_AT(shown.properties.files == listing->files && detailOf(shown.properties, L"Note") == narrow(incomplete), i);
        previous = listing->files;
    }
    CHECK(previous > 2800 && previous < 3000);

    // bzip2 hands over a whole block at a time: three blocks of 14 entries, and the end marker closes the listing.
    const auto blocks = unpack(bzTarBlocks);
    CHECK(blocks.size() == 552);
    struct Cut {
        size_t at, files;
    };
    for (const auto& [at, files] : {Cut{10, 0}, {100, 0}, {181, 0}, {182, 14}, {300, 14}, {358, 14}, {359, 28}, {450, 28},
                                    {541, 28}, {542, 42}, {547, 42}, {552, 42}}) {
        const auto shown = show(at % 2 ? ".bz2" : ".tbz2", Bytes(blocks).first(at));
        const auto listing = take(stream::streamListing(shown.doc));
        if (files == 0) {
            CHECK_AT(!listing && valueOf(shown.card, L"Note") == "The compressed data ends unexpectedly", at);
            CHECK_AT(valueOf(shown.card, L"Unpacked") == "<none>" && valueOf(shown.card, L"Content") == "<none>", at);
            continue;
        }
        CHECK_AT(listing && listing->files == files && listing->folders == 6, at);
        CHECK_AT(listing->note == (files < 42 ? incomplete : std::wstring()), at);
    }

    // A complete compressed stream whose tar stops inside an entry is flagged; one that stops between entries is not.
    const auto tar = str(tarArchive({{"a.txt", std::string(1000, 'x')}, {"b.txt", std::string(1000, 'y')}}, false));
    CHECK(tar.size() == 3072);
    struct Tar {
        size_t at, files;
        bool flagged;
    };
    for (const auto& [at, files, flagged] :
         {Tar{3072, 2, false}, {1536, 1, false}, {2048, 2, true}, {1700, 1, true}, {1000, 1, true}, {600, 1, true}}) {
        const auto shown = show(".zst", zStored(std::string_view(tar).substr(0, at)));
        const auto listing = take(stream::streamListing(shown.doc));
        CHECK_AT(listing && listing->files == files, at);
        CHECK_AT(listing->note == (flagged ? incomplete : std::wstring()), at);
    }
    auto junk = zStored(tar);
    append(junk, "junk"sv);   // bytes after the frame say the file was not written by a tar tool that ended the archive
    const auto afterwards = show(".zst", junk);
    CHECK(take(stream::streamListing(afterwards.doc))->note == incomplete);
    auto terminated = zStored(str(tarFixture()));
    append(terminated, "junk"sv);
    const auto closed = take(stream::streamListing(show(".zst", terminated).doc));
    CHECK(closed && closed->files == 5 && closed->note.empty());
}

EVE_TEST(stream_plain_payloads_get_a_card_with_sizes_format_and_first_lines) {
    struct Row {
        std::string_view name, ext, packed;
        std::string payload, format, content;
    };
    const auto text = textPayload();
    const std::vector<Row> rows{
        {"bz text", ".bz2", bzText, text, "bzip2 (level 9)", "ASCII text"},
        {"bz level 1", ".bz2", bzTextLevel1, text, "bzip2 (level 1)", "ASCII text"},
        {"bz binary", ".bz2", bzBinary, noise(1500), "bzip2 (level 9)", "Binary data"},
        {"bz empty", ".bz2", bzEmpty, "", "bzip2 (level 9)", "Empty"},
        {"bz two streams", ".bz2", bzMulti, "first stream\nsecond stream\n", "bzip2 (level 9)", "ASCII text"},
        {"bz runs", ".bz2", bzRepeat, repeatPayload(), "bzip2 (level 9)", "ASCII text"},
        {"bz french", ".bz2", bzFrench, frenchPayload(), "bzip2 (level 9)", "UTF-8 text"},
        {"bz three blocks", ".bz2", bzBlocks, blocksPayload(), "bzip2 (level 1)", "Binary data"},
        {"bz two blocks", ".bz2", bzBlocksTwo, repeatPayload().substr(0, 30000) + text, "bzip2 (level 2)", "ASCII text"},
        {"zs text", ".zst", zsText, text, "Zstandard (window 2.1 KiB, checksum)", "ASCII text"},
        {"zs no checksum", ".zst", zsTextPlain, text, "Zstandard (window 2.1 KiB)", "ASCII text"},
        {"zs streaming", ".zst", zsTextStream, text, "Zstandard (window 2 MiB)", "ASCII text"},
        {"zs binary", ".zst", zsBinary, noise(1500), "Zstandard (window 1.5 KiB, checksum)", "Binary data"},
        {"zs runs", ".zst", zsRepeat, repeatPayload(), "Zstandard (window 172.9 KiB, checksum)", "ASCII text"},
        {"zs french", ".zst", zsFrench, frenchPayload(), "Zstandard (window 242 B, checksum)", "UTF-8 text"},
        {"zs two frames", ".zst", zsMulti, "first frame\nsecond frame\n", "Zstandard (window 12 B)", "ASCII text"},
        {"zs 1 MiB window", ".zst", zsWindow, text, "Zstandard (window 1 MiB, checksum)", "ASCII text"},
        {"zs 128 MiB window", ".zst", zsWindow27, text, "Zstandard (window 128 MiB)", "ASCII text"},
    };
    for (const auto& row : rows) {
        const auto packed = unpack(row.packed);
        const auto shown = show(row.ext, packed);
        const auto& card = shown.card;
        CHECK_AT(card.title == (row.ext == ".bz2" ? L"bzip2 compressed data" : L"Zstandard compressed data"), row.name);
        CHECK_AT((labelsOf(card) == std::vector<std::string>{"Format", "Packed", "Unpacked", "Content"}), row.name);
        CHECK_AT(valueOf(card, L"Format") == row.format && valueOf(card, L"Content") == row.content, row.name);
        CHECK_AT(valueOf(card, L"Packed") == sizeIn(packed.size()), row.name);
        CHECK_AT(valueOf(card, L"Unpacked") == sizeIn(row.payload.size()), row.name);
        const bool isText = row.content == "ASCII text" || row.content == "UTF-8 text";
        const auto head = std::string_view(row.payload).substr(0, 64 * 1024);   // the card reads lines from the head only
        CHECK_AT(shownLines(card) == (isText ? expectedLines(head) : std::vector<std::string>{}), row.name);

        const auto& p = shown.properties;
        CHECK_AT(p.comment == widen(row.content + " | " + sizeIn(row.payload.size())), row.name);
        CHECK_AT(p.files == 0 && p.folders == 0 && p.bytes == 0, row.name);
        CHECK_AT(p.details.size() == 4 && p.details[0].first == L"Compressed size" && p.details[1].first == L"Uncompressed size" &&
                     p.details[2].first == L"Format" && p.details[3].first == L"Content",
                 row.name);
        CHECK_AT(detailOf(p, L"Compressed size") == sizeIn(packed.size()) &&
                     detailOf(p, L"Uncompressed size") == sizeIn(row.payload.size()) &&
                     detailOf(p, L"Format") == row.format && detailOf(p, L"Content") == row.content,
                 row.name);

        for (const UINT side : {32u, 256u}) validate(take(shown.doc.handler->render_thumbnail(shown.doc, side)), side);
        const auto page = take(shown.doc.handler->render_preview_page(shown.doc, 512, 7));
        validate(page.bitmap, 512);
        CHECK_AT(page.total == 0 && page.first == 0, row.name);   // a card does not scroll
    }

    const auto card = show(".bz2", unpack(bzText)).card;
    CHECK(card.rows.size() == 4 + 1 + 20 && card.rows[4].label.empty() && card.rows[4].value.empty());
    CHECK(card.rows[5].label == L"1" && card.rows[24].label == L"20");
    CHECK(card.rows[5].value == L"line 000: the quick brown fox jumps over the lazy dog");
    CHECK(valueOf(card, L"Packed") == "198 B" && valueOf(card, L"Unpacked") == "2.1 KiB");
    const auto empty = show(".zst", zStored("", 0));
    CHECK(empty.properties.comment == L"Empty | 0 B" && valueOf(empty.card, L"Unpacked") == "0 B");
}

EVE_TEST(stream_cards_and_trees_speak_french) {
    const auto packed = unpack(zsText);
    const auto zs = show(".zst", packed, true);
    CHECK(zs.card.title == L"Données compressées Zstandard");
    CHECK((labelsOf(zs.card) == std::vector<std::string>{"Format", "Compressé", "Décompressé", "Contenu"}));
    CHECK(valueOf(zs.card, L"Format") == std::format("Zstandard (fenêtre {}, somme de contrôle)", sizeIn(2160, true)));
    CHECK(valueOf(zs.card, L"Contenu") == "Texte ASCII");
    CHECK(valueOf(zs.card, L"Compressé") == sizeIn(packed.size(), true) && valueOf(zs.card, L"Décompressé") == sizeIn(2160, true));
    CHECK(shownLines(zs.card) == expectedLines(textPayload()));
    CHECK(zs.properties.comment == widen("Texte ASCII | " + sizeIn(2160, true)));
    CHECK(zs.properties.details.size() == 4 && zs.properties.details[0].first == L"Taille compressée" &&
          zs.properties.details[1].first == L"Taille décompressée" && zs.properties.details[3].first == L"Contenu");

    const auto bz = show(".bz2", unpack(bzText), true);
    CHECK(bz.card.title == L"Données compressées bzip2" && valueOf(bz.card, L"Format") == "bzip2 (niveau 9)");
    const auto accents = show(".bz2", unpack(bzFrench), true);   // the payload's own accents go through untouched
    CHECK(valueOf(accents.card, L"Contenu") == "Texte UTF-8");
    CHECK(shownLines(accents.card) == expectedLines(frenchPayload()));
    CHECK(shownLines(accents.card)[2] == "Œuvres complètes — « guillemets » et tabulation    ici.");

    const auto tree = show(".tzst", unpack(zsTar), true);
    CHECK(tree.properties.comment == widen(std::format("5 fichiers | 3 dossiers | {}", sizeIn(899, true))));
    CHECK(tree.properties.details.front().first == L"Taille compressée");
    CHECK(detailOf(tree.properties, L"Format") == std::format("TAR + Zstandard (fenêtre {}, somme de contrôle)", sizeIn(7680, true)));
    const auto blocks = unpack(bzTarBlocks);
    const auto partial = show(".tbz2", Bytes(blocks).first(300), true);
    CHECK(detailOf(partial.properties, L"Remarque") == "Liste partielle : le fichier est incomplet");

    const auto dictionary = show(".zst", unpack(zsDict), true);
    CHECK((labelsOf(dictionary.card) == std::vector<std::string>{"Format", "Compressé", "Décompressé", "Dictionnaire", "Remarque"}));
    CHECK(valueOf(dictionary.card, L"Dictionnaire") == "ID 885228396");
    CHECK(valueOf(dictionary.card, L"Remarque") == "Nécessite un dictionnaire");
    const auto wide = show(".zst", zFrame(zHeader(28), {zRaw("hello")}), true);
    CHECK(valueOf(wide.card, L"Remarque") == "Fenêtre trop grande pour l’aperçu");
    const auto cut = show(".zst", sixteenth(packed, 8), true);
    CHECK(valueOf(cut.card, L"Remarque") == "Les données compressées se terminent prématurément");
    auto damaged = packed;
    damaged[packed.size() * 5 / 16] ^= std::byte{0x10};
    CHECK(valueOf(show(".zst", damaged, true).card, L"Remarque") == "Les données compressées sont endommagées");

    // Every sentence the handler can produce has a French form.
    const auto french = take(Language::parse("fr"));
    for (const auto sentence : {L"Packed", L"Unpacked", L"Content", L"Compressed size", L"Uncompressed size", L"Dictionary", L"Note",
                                L"level", L"window", L"checksum", L"bzip2 compressed data", L"Zstandard compressed data",
                                L"Partial listing: archive is large", L"Partial listing: the file is incomplete",
                                L"Partial listing: the data is damaged", L"The compressed data ends unexpectedly",
                                L"The compressed data is damaged", L"Needs a dictionary", L"Window too large to preview", L"MiB"})
        CHECK_AT(french.text(sentence) != sentence, narrow(sentence));
}

// ---- what the payload is, and what the handler cannot decode ---------------------------------------------------------
EVE_TEST(stream_the_payload_kind_is_named_from_its_first_bytes) {
    struct Row {
        std::string_view name;
        std::string payload, content;
        Lines lines;
    };
    const std::vector<Row> rows{
        {"png", str(solidPng(8, 8, 0x336699)), "PNG image", {}},
        {"jpeg", str(solidJpeg(8, 8)), "JPEG image", {}},
        {"pdf", "%PDF-1.7\n%\xe2\xe3\xcf\xd3\n1 0 obj\n", "PDF document", {}},
        {"gzip", str(gzip("hello")), "gzip data", {}},
        {"zip", str(packZip({{"a.txt", "hello"}})), "ZIP archive", {}},
        {"7z", std::string("7z\xbc\xaf\x27\x1c\0\x04", 8) + std::string(64, '\0'), "7-Zip archive", {}},
        {"sqlite", std::string("SQLite format 3\0", 16) + std::string(64, '\0'), "SQLite database", {}},
        {"elf", std::string("\x7f" "ELF\x02\x01\x01\0", 8) + std::string(64, '\0'), "ELF executable", {}},
        {"pe", str(portableExecutable()), "Windows executable", {}},
        {"bzip2 inside", str(unpack(bzText)), "bzip2 data", {}},
        {"zstd inside", str(unpack(zsText)), "Zstandard data", {}},
        {"binary", noise(600), "Binary data", {}},
        {"xml", "<?xml version=\"1.0\"?>\n<root><item>1</item></root>\n", "XML document",
         {"<?xml version=\"1.0\"?>", "<root><item>1</item></root>"}},
        {"json", "{\"name\": \"eve\", \"tags\": [1, 2, 3]}\n", "JSON data", {"{\"name\": \"eve\", \"tags\": [1, 2, 3]}"}},
        {"html", "<!DOCTYPE html>\n<html><body>hello</body></html>\n", "HTML document",
         {"<!DOCTYPE html>", "<html><body>hello</body></html>"}},
        {"utf-16", utf16le(u"first\nsecond\n"), "UTF-16 text", {"first", "second"}},
        {"latin 1", "Caf\xe9 cr\xe8me br\xfbl\xe9" "e\nsecond line\n", "Text (8-bit)", {"Café crème brûlée", "second line"}},
        {"utf-8", "Caf\xc3\xa9 cr\xc3\xa8me\nsecond line\n", "UTF-8 text", {"Café crème", "second line"}},
        {"ascii", "hello, world\nsecond line\n", "ASCII text", {"hello, world", "second line"}},
    };
    for (const auto& row : rows) {
        const auto shown = show(".zst", zStored(row.payload, row.payload.size()));
        CHECK_AT(valueOf(shown.card, L"Content") == row.content, row.name);
        CHECK_AT(shownLines(shown.card) == row.lines, row.name);
        CHECK_AT(valueOf(shown.card, L"Unpacked") == sizeIn(row.payload.size()), row.name);
        CHECK_AT(shown.properties.comment == widen(row.content + " | " + sizeIn(row.payload.size())), row.name);
    }
}

EVE_TEST(stream_zstd_frames_the_handler_cannot_decode_still_get_an_honest_card) {
    const auto dictionary = show(".zst", unpack(zsDict));
    CHECK((labelsOf(dictionary.card) == std::vector<std::string>{"Format", "Packed", "Unpacked", "Dictionary", "Note"}));
    CHECK(valueOf(dictionary.card, L"Format") == "Zstandard (window 189 B)");
    CHECK(valueOf(dictionary.card, L"Packed") == "34 B" && valueOf(dictionary.card, L"Unpacked") == "189 B");
    CHECK(valueOf(dictionary.card, L"Dictionary") == "ID 885228396" && valueOf(dictionary.card, L"Note") == "Needs a dictionary");
    CHECK(dictionary.properties.comment == L"Zstandard (window 189 B) | 189 B");
    CHECK(detailOf(dictionary.properties, L"Note") == "Needs a dictionary" && detailOf(dictionary.properties, L"Content") == "<none>");
    const auto named = show(".tzst", unpack(zsDict));   // a tar name does not invent a tree
    CHECK(take(stream::streamListing(named.doc)) == nullptr && valueOf(named.card, L"Note") == "Needs a dictionary");

    const std::vector<std::pair<unsigned, std::string>> windows{
        {28, "Zstandard (window 256 MiB)"},
        {29, "Zstandard (window 512 MiB)"},
        {31, "Zstandard (window " + sizeIn(uint64_t(1) << 31) + ")"},
        {35, "Zstandard"},   // beyond what the decoder library parses: no window to show
        {41, "Zstandard"},
    };
    for (const auto& [log, format] : windows) {
        const auto wide = show(".zst", zFrame(zHeader(log), {zRaw("hello")}));
        CHECK_AT(valueOf(wide.card, L"Note") == "Window too large to preview" && valueOf(wide.card, L"Format") == format, log);
        CHECK_AT(valueOf(wide.card, L"Unpacked") == "<none>" && valueOf(wide.card, L"Content") == "<none>", log);
        CHECK_AT(valueOf(wide.card, L"Packed") == sizeIn(zFrame(zHeader(log), {zRaw("hello")}).size()), log);
        CHECK_AT(take(stream::streamListing(wide.doc)) == nullptr && wide.properties.files == 0, log);
    }
    const auto widest = show(".tzst", zFrame(zHeader(28), {zRaw("hello")}));   // and a tar name changes nothing here either
    CHECK(valueOf(widest.card, L"Note") == "Window too large to preview" && take(stream::streamListing(widest.doc)) == nullptr);
    const auto single = show(".zst", zFrame(zHeader(0, uint64_t(1) << 41, 0, false, true), {zRaw("hello")}));   // the window is the size
    CHECK(valueOf(single.card, L"Format") == "Zstandard (window " + sizeIn(uint64_t(1) << 41) + ")");
    CHECK(valueOf(single.card, L"Note") == "Window too large to preview" && valueOf(single.card, L"Unpacked") == "<none>");

    const auto skippableOnly = show(".zst", zSkippable(0, 0));
    CHECK(valueOf(skippableOnly.card, L"Format") == "Zstandard" && valueOf(skippableOnly.card, L"Unpacked") == "0 B");
    CHECK(valueOf(skippableOnly.card, L"Content") == "Empty" && skippableOnly.properties.comment == L"Empty | 0 B");

    const auto plain = show(".zst", unpack(zsText));
    Buffer prefixed = zSkippable(3, 10);
    append(prefixed, unpack(zsText));
    const auto skipped = show(".zst", prefixed);
    CHECK(skipped.card.rows.size() == plain.card.rows.size() && shownLines(skipped.card) == shownLines(plain.card));
    CHECK(valueOf(skipped.card, L"Format") == valueOf(plain.card, L"Format"));   // the frame header is read past the skippable one
    CHECK(valueOf(skipped.card, L"Unpacked") == "2.1 KiB" && valueOf(skipped.card, L"Packed") == sizeIn(prefixed.size()));

    Buffer crowded;   // more skippable frames than the header reader will hop over: the window stays unknown, the text is found
    for (unsigned i = 0; i < 5000; ++i) append(crowded, zSkippable(i % 16, 0));
    append(crowded, unpack(zsText));
    const auto start = Clock::now();
    const auto many = show(".zst", crowded);
    CHECK(secondsSince(start) < 8);
    CHECK(valueOf(many.card, L"Format") == "Zstandard" && valueOf(many.card, L"Content") == "ASCII text");
    CHECK(valueOf(many.card, L"Unpacked") == "2.1 KiB" && shownLines(many.card) == expectedLines(textPayload()));

    const auto declared = show(".zst", zRuns(5000, 0, true));   // 625 MiB announced by the frame header, never decoded
    CHECK(valueOf(declared.card, L"Unpacked") == sizeIn(uint64_t(5000) * 128 * 1024));
    CHECK(valueOf(declared.card, L"Content") == "Binary data" && valueOf(declared.card, L"Note") == "<none>");
    const auto undeclared = show(".zst", zRuns(5000));   // nothing announced: only a lower bound
    CHECK(valueOf(undeclared.card, L"Unpacked").starts_with("> ") && valueOf(undeclared.card, L"Content") == "Binary data");
}

// ---- hostile and failing sources ---------------------------------------------------------------------------------------
namespace {
// A stream that makes its bytes up as they are read: `head`, then `pattern` over and over, up to the declared size.
class Generated final : public IByteStream {
public:
    Generated(Buffer head, Buffer pattern, uint64_t declared, std::chrono::milliseconds delay = {}, uint64_t failFrom = UINT64_MAX)
        : head_(std::move(head)), pattern_(std::move(pattern)), declared_(declared), delay_(delay), failFrom_(failFrom) {}
    uint64_t size() const override { return declared_; }
    Result<Buffer> read(uint64_t offset, size_t length) const override {
        ++reads;
        total += length;
        largest = std::max(largest, length);
        if (offset + length > declared_ || offset + length > failFrom_) return fail("generated stream: read refused");
        std::this_thread::sleep_for(delay_);
        Buffer out(length);
        for (size_t i = 0; i < length; ++i) {
            const uint64_t at = offset + i;
            out[i] = at < head_.size() ? head_[at] : pattern_[(at - head_.size()) % pattern_.size()];
        }
        return out;
    }
    wil::com_ptr<IStream> rewind() const override { return {}; }
    mutable size_t reads = 0, largest = 0;
    mutable uint64_t total = 0;

private:
    Buffer head_, pattern_;
    uint64_t declared_;
    std::chrono::milliseconds delay_;
    uint64_t failFrom_;
};
Shown showStream(std::string_view ext, std::shared_ptr<IByteStream> input) {
    Shown shown{take(HandlerRegistry{}.open(std::string(ext), std::move(input))), {}, {}};
    shown.doc.language = take(Language::parse("en"));
    shown.card = take(stream::streamCard(shown.doc));
    shown.properties = take(shown.doc.handler->read_properties(shown.doc));
    return shown;
}
Buffer flipped(Bytes sample, size_t sixteenths) {
    Buffer out(sample.begin(), sample.end());
    out[sample.size() * sixteenths / 16] ^= std::byte{0x10};
    return out;
}
}

EVE_TEST(stream_expansion_bombs_stop_at_the_budget_and_read_little) {
    // A tar whose one entry claims 4 GiB, followed by endless 128 KiB runs of zeros, each coded in four bytes.
    Buffer head = zHeader(20, uint64_t(1) << 40);
    append(head, zRaw(str(tarBlock("bomb.bin", uint64_t(4) << 30, '0')), false));
    auto endless = std::make_shared<Generated>(std::move(head), Buffer{std::byte{2}, std::byte{0}, std::byte{0x10}, std::byte{0}},
                                               uint64_t(1) << 40);
    auto start = Clock::now();
    const auto bomb = showStream(".zst", endless);
    const auto listing = take(stream::streamListing(bomb.doc));
    CHECK(listing && listing->files == 1 && listing->folders == 0 && listing->bytes == (uint64_t(4) << 30));
    CHECK(listing->note == L"Partial listing: archive is large");
    CHECK(secondsSince(start) < 15 && endless->largest <= 64 * 1024 && endless->total < MiB);   // 256 MiB came out of about 64 KiB
    const auto reads = endless->reads;
    (void)take(bomb.doc.handler->render_thumbnail(bomb.doc, 64));
    (void)take(bomb.doc.handler->render_preview(bomb.doc, 256));
    CHECK(endless->reads == reads);   // everything after the first pass comes from the cached listing

    start = Clock::now();   // the same claim inside a bzip2 stream that expands a gigabyte
    const auto bzBomb = show(".tbz2", unpack(bzTarBomb));
    const auto bzListing = take(stream::streamListing(bzBomb.doc));
    CHECK(bzListing && bzListing->files == 1 && bzListing->folders == 1 && bzListing->bytes == MiB * 1024);
    CHECK(bzListing->note == L"Partial listing: archive is large" && secondsSince(start) < 15);

    // A plain payload without an end: a 1 TiB file of bzip2 streams is measured, not counted.
    const auto twice = unpack(bzText);
    auto chained = std::make_shared<Generated>(twice, twice, uint64_t(1) << 40);
    start = Clock::now();
    const auto plain = showStream(".bz2", chained);
    CHECK(secondsSince(start) < 10 && chained->largest <= 64 * 1024 && chained->total < 2 * MiB);
    CHECK(valueOf(plain.card, L"Unpacked").starts_with("> ") && valueOf(plain.card, L"Content") == "ASCII text");
    CHECK(shownLines(plain.card) == expectedLines(textPayload()) && valueOf(plain.card, L"Packed") == sizeIn(uint64_t(1) << 40));

    start = Clock::now();   // one 900 kB block that inflates to 46 MB
    const auto inflated = show(".bz2", bzStream(9, {bwtBomb(180000)}));
    CHECK(secondsSince(start) < 10);
    CHECK(valueOf(inflated.card, L"Unpacked").starts_with("> ") && valueOf(inflated.card, L"Content") == "Binary data");
}

EVE_TEST(stream_a_slow_or_failing_source_ends_the_preview_on_time) {
    // Skippable frame of 4 GiB, served at 20 reads per second: the preview gives up after its time cap, without an error.
    Buffer head = buffer("\x50\x2a\x4d\x18\xff\xff\xff\xff"sv);
    auto slow = std::make_shared<Generated>(std::move(head), Buffer{std::byte{0x5a}}, uint64_t(1) << 40, 50ms);
    const auto start = Clock::now();
    const auto shown = showStream(".zst", slow);
    const auto seconds = secondsSince(start);
    CHECK(seconds > 1 && seconds < 10);
    CHECK(slow->largest <= 64 * 1024 && slow->reads < 100);
    CHECK(valueOf(shown.card, L"Format") == "Zstandard" && valueOf(shown.card, L"Packed") == sizeIn(uint64_t(1) << 40));
    CHECK(valueOf(shown.card, L"Unpacked") == "<none>" && valueOf(shown.card, L"Content") == "<none>");
    CHECK(valueOf(shown.card, L"Note") == "<none>");

    // A read that fails after the first 64 KiB ends the listing like a truncated file.
    const auto packed = zStored(manyEntries());
    auto flaky = std::make_shared<Generated>(packed, Buffer{std::byte{0}}, packed.size(), 0ms, 100000);
    const auto cut = showStream(".zst", flaky);
    const auto listing = take(stream::streamListing(cut.doc));
    CHECK(listing && listing->files >= 120 && listing->files <= 128 && listing->folders == 31);
    CHECK(listing->note == L"Partial listing: the file is incomplete");

    // A read that fails exactly where a frame ends must not pass for the end of the file.
    const auto frames = join({zStored(std::string(65536 - 9, 'a')), zStored(std::string(1000, 'b'))});
    auto boundary = std::make_shared<Generated>(frames, Buffer{std::byte{0}}, frames.size(), 0ms, 65536);
    const auto atBoundary = showStream(".zst", boundary);
    CHECK(valueOf(atBoundary.card, L"Unpacked") == "> " + sizeIn(65536 - 9));
    CHECK(valueOf(atBoundary.card, L"Note") == "The compressed data ends unexpectedly");
}

EVE_TEST(stream_damaged_data_is_reported_and_never_trusted) {
    const std::string damaged = "The compressed data is damaged", treeDamaged = "Partial listing: the data is damaged";
    struct Row {
        std::string_view name, ext;
        Buffer packed;
    };
    for (const auto& row : {Row{"zstd text", ".zst", unpack(zsText)}, Row{"zstd tar", ".zst", unpack(zsTar)},
                            Row{"zstd tar, tar name", ".tzst", unpack(zsTar)}}) {
        for (size_t i = 1; i < 16; i += 2) {   // the block or the checksum catches every flip before any byte comes out
            const auto shown = show(row.ext, flipped(row.packed, i));
            const auto what = std::format("{} at {}/16", row.name, i);
            CHECK_AT(valueOf(shown.card, L"Note") == damaged && detailOf(shown.properties, L"Note") == damaged, what);
            CHECK_AT(valueOf(shown.card, L"Unpacked") == "<none>" && valueOf(shown.card, L"Content") == "<none>", what);
        }
    }
    for (const auto& row : {Row{"bzip2 text", ".bz2", unpack(bzText)}, Row{"bzip2 tar", ".bz2", unpack(bzTar)},
                            Row{"bzip2 tar, tar name", ".tbz2", unpack(bzTar)}}) {
        for (size_t i = 1; i < 16; i += 2) {   // block checksums: whatever came out before the error is flagged, never silent
            const auto shown = show(row.ext, flipped(row.packed, i));
            const auto listing = take(stream::streamListing(shown.doc));
            const auto note = listing ? narrow(listing->note) : valueOf(shown.card, L"Note");
            CHECK_AT(note == damaged || note == treeDamaged, std::format("{} at {}/16: {}", row.name, i, note));
        }
    }

    // The earlier blocks of a damaged file are still listed.
    const auto blocks = unpack(bzTarBlocks);
    for (const auto& [at, survivors] : {std::pair<size_t, size_t>{190, 14}, {230, 14}, {270, 14}, {310, 14}, {350, 14}, {370, 28},
                                        {410, 28}, {450, 28}, {490, 28}, {530, 28}}) {
        auto copy = blocks;
        copy[at] ^= std::byte{0x10};
        const auto shown = show(".bz2", copy);
        const auto listing = take(stream::streamListing(shown.doc));
        CHECK_AT(listing && listing->files >= survivors && listing->files <= 42 && narrow(listing->note) == treeDamaged, at);
    }
}

EVE_TEST(stream_truncated_plain_payloads_show_a_prefix_and_a_lower_bound) {
    std::string longText;
    for (int i = 0; i < 10; ++i) longText += textPayload();
    struct Sample {
        std::string_view name, ext;
        Buffer packed;
        std::string payload;
    };
    const std::vector<Sample> samples{
        {"bzip2 blocks", ".bz2", unpack(bzBlocks), blocksPayload()},
        {"bzip2 streams", ".bz2", unpack(bzMulti), "first stream\nsecond stream\n"},
        {"zstd frames", ".zst", unpack(zsMulti), "first frame\nsecond frame\n"},
        {"zstd raw block", ".zst", zStored(longText), longText},
    };
    for (const auto& sample : samples) {
        const auto expected = expectedLines(sample.payload);
        for (size_t i = 1; i < 16; ++i) {
            const auto cut = sixteenth(sample.packed, i);
            if (!accepts(sample.ext, cut)) continue;   // too short to look like the format at all
            const auto what = std::format("{} at {}/16", sample.name, i);
            const auto shown = show(sample.ext, cut);
            const auto note = valueOf(shown.card, L"Note"), unpacked = valueOf(shown.card, L"Unpacked");
            // A cut that lands between two frames or streams is a complete, shorter file.
            CHECK_AT(note == "The compressed data ends unexpectedly" || (note == "<none>" && !unpacked.starts_with("> ")), what);
            if (note != "<none>") CHECK_AT(unpacked == "<none>" || unpacked.starts_with("> "), what);

            const auto lines = shownLines(shown.card);
            CHECK_AT(lines.size() <= expected.size(), what);
            for (size_t k = 0; k < lines.size(); ++k)   // the last line may be cut in two, the others are whole
                CHECK_AT(k + 1 == lines.size() ? expected[k].starts_with(lines[k]) : lines[k] == expected[k], what);
            if (sample.name == "zstd raw block") {   // a raw block is streamed as it arrives: 9 bytes of framing, then text
                CHECK_AT(unpacked == "> " + sizeIn(cut.size() - 9) && lines == expected, what);
                CHECK_AT(valueOf(shown.card, L"Content") == "ASCII text", what);
            }
        }
    }
}

EVE_TEST(stream_handler_survives_mutated_files) {
    fuzz(".bz2", unpack(bzTar), 32);
    fuzz(".tbz2", unpack(bzTar), 32, 11);
    fuzz(".bz2", unpack(bzText), 32, 13);
    fuzz(".zst", unpack(zsTar), 32);
    fuzz(".tzst", unpack(zsTar), 32, 11);
    fuzz(".zst", unpack(zsText), 32, 13);
    fuzz(".zst", unpack(zsDict), 16);
}
