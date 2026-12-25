/* The bundled Bluedroid decoder advertises its full range. Limit only the
 * local sink capability, leaving selected configurations and peers intact. */
#include "sdkconfig.h"
#include "common/bt_target.h"
#include "stack/a2d_api.h"
#include "stack/a2d_sbc.h"

extern const tA2D_SBC_CIE bta_av_co_sbc_sink_caps;
extern tA2D_STATUS __real_A2D_BldSbcInfo(UINT8 media, tA2D_SBC_CIE *caps, UINT8 *result);

tA2D_STATUS __wrap_A2D_BldSbcInfo(UINT8 media, tA2D_SBC_CIE *caps, UINT8 *result)
{
    if (caps != &bta_av_co_sbc_sink_caps || caps->max_bitpool <= CONFIG_TIANYI_SBC_MAX_BITPOOL) {
        return __real_A2D_BldSbcInfo(media, caps, result);
    }
    tA2D_SBC_CIE limited = *caps;
    limited.max_bitpool = CONFIG_TIANYI_SBC_MAX_BITPOOL;
    return __real_A2D_BldSbcInfo(media, &limited, result);
}
