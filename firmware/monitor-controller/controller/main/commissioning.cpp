#include "controller_private.h"
#include <cstring>
#include <esp_matter.h>
#include <esp_matter_providers.h>
#include <crypto/CHIPCryptoPAL.h>
#include <platform/CommissionableDataProvider.h>

class MonitorCommissioningData final : public chip::DeviceLayer::CommissionableDataProvider {
    chip::Crypto::Spake2pVerifier verifier;
    bool generated = false;
public:
    CHIP_ERROR GetSetupDiscriminator(uint16_t &value) override { value = MATTER_DISCRIMINATOR; return CHIP_NO_ERROR; }
    CHIP_ERROR SetSetupDiscriminator(uint16_t) override { return CHIP_ERROR_NOT_IMPLEMENTED; }
    CHIP_ERROR GetSetupPasscode(uint32_t &value) override { value = MATTER_PIN; return CHIP_NO_ERROR; }
    CHIP_ERROR SetSetupPasscode(uint32_t) override { return CHIP_ERROR_NOT_IMPLEMENTED; }
    CHIP_ERROR GetSpake2pIterationCount(uint32_t &value) override { value = 1000; return CHIP_NO_ERROR; }
    CHIP_ERROR GetSpake2pSalt(chip::MutableByteSpan &out) override {
        constexpr size_t length = sizeof(MATTER_SALT)-1;
        if (out.size() < length) return CHIP_ERROR_BUFFER_TOO_SMALL;
        memcpy(out.data(), MATTER_SALT, length); out.reduce_size(length);
        return CHIP_NO_ERROR;
    }
    CHIP_ERROR GetSpake2pVerifier(chip::MutableByteSpan &out, size_t &length) override {
        if (!generated) {
            CHIP_ERROR error = verifier.Generate(1000,
                chip::ByteSpan(reinterpret_cast<const uint8_t *>(MATTER_SALT), sizeof(MATTER_SALT)-1), MATTER_PIN);
            if (error != CHIP_NO_ERROR) return error;
            generated = true;
        }
        CHIP_ERROR error = verifier.Serialize(out);
        if (error == CHIP_NO_ERROR) length = out.size();
        return error;
    }
};

void configure_commissioning()
{
    static MonitorCommissioningData provider;
    esp_matter::set_custom_commissionable_data_provider(&provider);
}
