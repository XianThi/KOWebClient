// ============================================================================
//  Captcha (ManagerApp CaptchaFlow + PinOcr'dan aktarıldı)
//
//   Sunucu:  C0 | 01 | 01/06 | bayrak | u32 uzunluk | TGA (256x64)
//   OCR:     TGA -> HTTP POST http://<captcha>/api/recognize/tga -> {"code":"AB12","confidence":0.93}
//   Cevap:   C0 | 01 | 02/07 | u16 uzunluk | kod
//   Sonuç:   C0 | 01 | 02/07 | 01 = kabul, diğer = ret
//   Ret / OCR hatası / 10 sn yanıtsızlık -> 3 sn sonra yenileme isteği (C0 01 01) -> yeni resim.
//
//  OCR isteği iş havuzunda çalışır (RunBlocking); karakterin strand'ini bekletmez.
//  Giriş sırasında captcha gelirse karakter listesi captcha kabul edilene kadar istenmez.
// ============================================================================

#include "Game/PlayerCharacter.h"
#include "Core/Logger.h"
#include "Net/HttpClient.h"

#include <cmath>

// ManagerApp Image::fromTga ile aynı kabul koşulları; captcha 256x64 olmalı.
static std::string ValidateCaptchaTga(const Bytes& tga)
{
    if (tga.size() < 18)
        return "TGA çok kısa";
    const size_t idLength = tga[0];
    const int width = tga[12] | (tga[13] << 8);
    const int height = tga[14] | (tga[15] << 8);
    const int bpp = tga[16];
    if (tga[1] != 0 || tga[2] != 2 || (bpp != 24 && bpp != 32) || (tga[17] & 0xC0))
        return "desteklenmeyen TGA";
    if (width != 256 || height != 64)
        return std::format("256x64 resim bekleniyordu ({}x{})", width, height);
    if (18 + idLength + static_cast<size_t>(width) * height * (bpp / 8) > tga.size())
        return "TGA eksik veri";
    return {};
}

static Packet MakeCaptchaAnswerPacket(uint8 answerSub, const std::string& answer)
{
    // Normal CUICaptcha gönderici (exe VA 0x009CCE00..0x009CCE9A)
    Packet packet(WIZ_CAPTCHA);
    packet << uint8(1) << answerSub << static_cast<uint16>(answer.size());
    packet.append(answer.data(), answer.size());
    return packet;
}

static Packet MakeCaptchaRefreshPacket()
{
    // CUICaptcha::refresh (exe VA 0x009CCEF0..0x009CCF5D): C0 01 01
    Packet packet(WIZ_CAPTCHA);
    packet << uint8(1) << uint8(1);
    return packet;
}

void PlayerCharacter::OnCaptchaImage(const Packet& packet, uint8 sub)
{
    if (packet.size() < 7)
    {
        CaptchaFailed("Captcha başlığı eksik");
        return;
    }
    const uint32 length = packet.read<uint32>(3);
    if (!length || length > 2 * 1024 * 1024 || length != packet.size() - 7)
    {
        CaptchaFailed("Captcha resim uzunluğu geçersiz");
        return;
    }
    Bytes image(packet.contents() + 7, packet.contents() + packet.size());

    // Aynı resim tekrar gelirse (çözülürken) yok say
    if (m_captcha.active && (m_captcha.phase == "solving" || m_captcha.phase == "awaiting-result") && m_captcha.image == image)
        return;

    m_captchaTimer.cancel();
    m_captcha.image = std::move(image);
    m_captcha.answerSub = sub == 6 ? 7 : 2;
    m_captcha.active = true;
    m_captcha.phase = "received";
    m_captcha.message = "Captcha geldi";
    ++m_captcha.challenge;
    ++m_captcha.attempts;
    LOG_INFO("[{}] Captcha geldi (deneme {})", GetName(), m_captcha.attempts);

    // Oyundayken: yürüyüş durur, otomasyon captcha çözülene kadar bekler (eski captchaRouteHold)
    if (m_loginStep == LoginStep::InGame && IsMoving())
        StopMoving(true, "captcha");
    // Giriş sırasında: karakter listesi captcha kabul edilene kadar bekler.
    const LoginStep step = m_loginStep;
    if (step == LoginStep::GameLogin || step == LoginStep::CharacterList)
    {
        m_loginTimer.cancel();
        SetLoginStep(LoginStep::Captcha);
    }

    if (m_flow.settings.captchaHost.empty() || !m_flow.settings.captchaPort)
    {
        const std::string reason = "Sunucu captcha istedi; Captcha sunucusu tanımlı değil (Sunucular sayfasından ekleyin)";
        if (IsLoginFlowActive())
            FailLogin(reason, true);
        else
        {
            LOG_WARN("[{}] {}", GetName(), reason);
            SetStatus(reason, "error");
        }
        return;
    }

    const std::string error = ValidateCaptchaTga(m_captcha.image);
    if (!error.empty())
    {
        CaptchaFailed("Geçersiz captcha resmi: " + error);
        return;
    }
    SolveCaptcha();
}

void PlayerCharacter::SolveCaptcha()
{
    m_captcha.phase = "solving";
    m_captcha.message = "Captcha çözülüyor";
    SetStatus("Captcha çözülüyor", "warn");
    PublishCaptcha();

    struct OcrResult
    {
        std::string code;
        double confidence = 0;
        std::string error;
    };
    auto result = std::make_shared<OcrResult>();
    const uint64 challenge = m_captcha.challenge;
    const std::string url = std::format("http://{}:{}/api/recognize/tga", m_flow.settings.captchaHost, m_flow.settings.captchaPort);
    std::string body(m_captcha.image.begin(), m_captcha.image.end());

    RunBlocking("captcha OCR",
        [result, url, body = std::move(body)]() mutable {
            HttpRequest request = HttpRequest::PostBinary(url, std::move(body));
            request.headers.push_back({"Accept", "application/json"});
            request.timeout = std::chrono::seconds(30);
            const HttpResponse response = HttpClient::Send(request);
            if (!response.error.empty())
            {
                result->error = response.error;
                return;
            }
            if (response.status != 200)
            {
                result->error = std::format("OCR HTTP {}", response.status);
                return;
            }
            try
            {
                const auto json = response.Json();
                result->code = json.at("code").get<std::string>();
                result->confidence = json.at("confidence").get<double>();
            }
            catch (const std::exception& ex)
            {
                result->error = std::string("OCR yanıtı okunamadı: ") + ex.what();
                return;
            }
            const bool validCode = result->code.size() == 4
                && result->code.find_first_not_of("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz") == std::string::npos;
            if (!validCode || !std::isfinite(result->confidence) || result->confidence < 0 || result->confidence > 1)
                result->error = "OCR yanıtı geçersiz (4 harf/rakam ve 0-1 güven skoru bekleniyor)";
        },
        [this, result, challenge] {
            if (challenge != m_captcha.challenge || m_captcha.phase != "solving")
                return; // bu sırada yeni resim geldi veya giriş durdu
            if (!result->error.empty())
            {
                CaptchaFailed("[OCR] " + result->error);
                return;
            }
            LOG_INFO("[{}] [OCR] PIN={} güven=%{:.0f} (oyun sunucusuna gönderiliyor)", GetName(), result->code, result->confidence * 100);
            if (!SendGame(MakeCaptchaAnswerPacket(m_captcha.answerSub, result->code)))
            {
                CaptchaFailed("Captcha cevabı gönderilemedi");
                return;
            }
            m_captcha.phase = "awaiting-result";
            m_captcha.message = "Captcha cevabı doğrulanıyor";
            PublishCaptcha();
            ArmCaptchaTimer(std::chrono::seconds(10), challenge, "awaiting-result");
        });
}

void PlayerCharacter::OnCaptchaResult(bool accepted)
{
    m_captchaTimer.cancel();
    if (!accepted)
    {
        CaptchaFailed("Captcha yanlış");
        return;
    }
    OnCaptchaAccepted();
}

void PlayerCharacter::OnCaptchaAccepted()
{
    m_captcha.active = false;
    m_captcha.phase = "solved";
    m_captcha.message = "Captcha çözüldü";
    m_captcha.image.clear();
    PublishCaptcha();
    LOG_INFO("[{}] Captcha çözüldü ({}. deneme)", GetName(), m_captcha.attempts);

    if (m_loginStep == LoginStep::Captcha)
    {
        if (m_loginAccepted)
        {
            SetStatus("Captcha çözüldü", "ok");
            RequestCharacterList();
        }
        else
        {
            SetLoginStep(LoginStep::GameLogin); // giriş sonucu bekleniyor
            ArmLoginTimer(std::chrono::seconds(10));
        }
    }
    else if (m_loginStep == LoginStep::InGame)
    {
        SetStatus("Oyunda", "ok");
    }
}

void PlayerCharacter::CaptchaFailed(const std::string& message)
{
    LOG_WARN("[{}] {}; 3 sn sonra yeni captcha istenecek", GetName(), message);
    m_captcha.active = true;
    m_captcha.phase = "cooldown";
    m_captcha.message = message + " — yenileniyor";
    m_captcha.image.clear();
    PublishCaptcha();
    ArmCaptchaTimer(std::chrono::seconds(3), m_captcha.challenge, "cooldown");
}

void PlayerCharacter::ArmCaptchaTimer(std::chrono::milliseconds delay, uint64 challenge, const char* phase)
{
    std::weak_ptr<SocketHolder> weak = weak_from_this();
    std::string expected = phase;
    m_captchaTimer.expires_after(delay);
    m_captchaTimer.async_wait([weak, challenge, expected](const asio::error_code& ec) {
        if (ec)
            return;
        auto self = weak.lock();
        if (!self)
            return;
        ThreadPool::BusyScope busy(self->GetName());
        auto* p = static_cast<PlayerCharacter*>(self.get());
        if (p->m_captcha.challenge != challenge || p->m_captcha.phase != expected)
            return;

        if (expected == "cooldown")
        {
            if (!p->SendGame(MakeCaptchaRefreshPacket()))
                return;
            p->m_captcha.phase = "awaiting-image";
            p->m_captcha.message = "Yeni captcha istendi";
            p->PublishCaptcha();
            p->ArmCaptchaTimer(std::chrono::seconds(10), challenge, "awaiting-image");
        }
        else if (expected == "awaiting-result")
        {
            p->CaptchaFailed("Captcha sonucu gelmedi");
        }
        else if (expected == "awaiting-image")
        {
            p->CaptchaFailed("Captcha resmi gelmedi");
        }
    });
}

void PlayerCharacter::ResetCaptcha()
{
    m_captchaTimer.cancel();
    m_captcha = {};
    PublishCaptcha();
}

void PlayerCharacter::PublishCaptcha()
{
    nlohmann::json json = {
        {"active", m_captcha.active},
        {"phase", m_captcha.phase},
        {"attempts", m_captcha.attempts},
        {"message", m_captcha.message},
    };
    std::lock_guard lock(m_errorMutex);
    m_captchaJson = std::move(json);
}
