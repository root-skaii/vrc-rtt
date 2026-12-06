#include "core/languages.hpp"

#include <array>

namespace vrctt::core {

namespace {

constexpr std::array<LanguageSpec, 30> k_languages{{
    {
        "ru", "RU", "Russian", "Русский", "俄语", "ru",
        "VRChat, ВРЧат, Discord, аватар, мир, мут, фуллтрек, краш",
        "parakeet-tdt-0.6b-v3-q8",
        "Привет, рад познакомиться!",
        false,
    },
    {
        "ja", "JA", "Japanese", "日本語", "日语", "ja",
        "VRChat, アバター, ワールド, インスタンス, フレンド, フルトラ, リログ, チル, 無言勢",
        "whisper-large-v3-turbo-q8_0",
        "こんにちは、よろしくお願いします！",
        true,
    },
    {
        "en", "EN", "English", "English", "英语", "en",
        "VRChat, avatar, world, instance, full-body, relog, mute, Discord",
        "parakeet-tdt-0.6b-v3-q8",
        "Hello, nice to meet you!",
        false,
    },
    {
        "ko", "KO", "Korean", "한국어", "韩语", "ko",
        "VRChat, 아바타, 월드, 인스턴스, 풀트, 리로그, 뮤트, 디스코드",
        "qwen3-asr-0.6b-q8",
        "안녕하세요, 만나서 반가워요!",
        true,
    },
    {
        "zh", "ZH", "Chinese (Simplified)", "简体中文", "中文", "zh",
        "VRChat, 模型, 世界, 房间, 全身追踪, 静音, Discord",
        "qwen3-asr-0.6b-q8",
        "你好，很高兴认识你！",
        true,
    },
    {
        "zh-tw", "TW", "Chinese (Traditional)", "繁體中文", "繁体中文", "zh",
        "VRChat, 模型, 世界, 房間, 全身追蹤, 靜音, Discord",
        "qwen3-asr-0.6b-q8",
        "你好，很高興認識你！",
        true,
    },
    {
        "de", "DE", "German", "Deutsch", "德语", "de",
        "VRChat, Avatar, Welt, Instanz, Fullbody, Relog, Mute, Discord",
        "parakeet-tdt-0.6b-v3-q8",
        "Hallo, freut mich, dich kennenzulernen!",
        false,
    },
    {
        "fr", "FR", "French", "Français", "法语", "fr",
        "VRChat, avatar, monde, instance, fullbody, relog, mute, Discord",
        "parakeet-tdt-0.6b-v3-q8",
        "Bonjour, ravi de faire ta connaissance !",
        false,
    },
    {
        "es", "ES", "Spanish", "Español", "西班牙语", "es",
        "VRChat, avatar, mundo, instancia, fullbody, relog, mute, Discord",
        "parakeet-tdt-0.6b-v3-q8",
        "¡Hola, mucho gusto en conocerte!",
        false,
    },
    {
        "pt", "PT", "Portuguese", "Português", "葡萄牙语", "pt",
        "VRChat, avatar, mundo, instância, fullbody, relog, mute, Discord",
        "parakeet-tdt-0.6b-v3-q8",
        "Olá, prazer em te conhecer!",
        false,
    },
    {
        "it", "IT", "Italian", "Italiano", "意大利语", "it",
        "VRChat, avatar, mondo, istanza, fullbody, relog, mute, Discord",
        "parakeet-tdt-0.6b-v3-q8",
        "Ciao, piacere di conoscerti!",
        false,
    },
    {
        "pl", "PL", "Polish", "Polski", "波兰语", "pl",
        "VRChat, awatar, świat, instancja, fullbody, relog, mute, Discord",
        "parakeet-tdt-0.6b-v3-q8",
        "Cześć, miło cię poznać!",
        false,
    },
    {
        "uk", "UK", "Ukrainian", "Українська", "乌克兰语", "uk",
        "VRChat, аватар, світ, інстанс, фултрек, мут, Discord",
        "parakeet-tdt-0.6b-v3-q8",
        "Привіт, радий знайомству!",
        false,
    },
    {
        "tr", "TR", "Turkish", "Türkçe", "土耳其语", "tr",
        "VRChat, avatar, dünya, oda, fullbody, relog, mute, Discord",
        "whisper-large-v3-turbo-q8_0",
        "Merhaba, tanıştığıma memnun oldum!",
        false,
    },
    {
        "vi", "VI", "Vietnamese", "Tiếng Việt", "越南语", "vi",
        "VRChat, avatar, thế giới, phòng, fullbody, mute, Discord",
        "whisper-large-v3-turbo-q8_0",
        "Xin chào, rất vui được gặp bạn!",
        false,
    },
    {
        "th", "TH", "Thai", "ไทย", "泰语", "th",
        "VRChat, อวตาร, เวิลด์, ห้อง, ฟูลบอดี้, มิวต์, Discord",
        "whisper-large-v3-turbo-q8_0",
        "สวัสดี ยินดีที่ได้รู้จัก!",
        true,
    },
    {
        "id", "ID", "Indonesian", "Bahasa Indonesia", "印尼语", "id",
        "VRChat, avatar, world, instance, fullbody, relog, mute, Discord",
        "whisper-large-v3-turbo-q8_0",
        "Halo, senang bertemu denganmu!",
        false,
    },
    {
        "tl", "TL", "Filipino", "Filipino", "菲律宾语", "tl",
        "VRChat, avatar, world, instance, fullbody, relog, mute, Discord",
        "whisper-large-v3-turbo-q8_0",
        "Kamusta, ikinagagalak kitang makilala!",
        false,
    },
    {
        "nl", "NL", "Dutch", "Nederlands", "荷兰语", "nl",
        "VRChat, avatar, wereld, instance, fullbody, relog, mute, Discord",
        "parakeet-tdt-0.6b-v3-q8",
        "Hallo, leuk je te ontmoeten!",
        false,
    },
    {
        "sv", "SV", "Swedish", "Svenska", "瑞典语", "sv",
        "VRChat, avatar, värld, instans, fullbody, relog, mute, Discord",
        "parakeet-tdt-0.6b-v3-q8",
        "Hej, trevligt att träffas!",
        false,
    },
    {
        "fi", "FI", "Finnish", "Suomi", "芬兰语", "fi",
        "VRChat, avatar, maailma, instanssi, fullbody, mute, Discord",
        "parakeet-tdt-0.6b-v3-q8",
        "Moi, hauska tavata!",
        false,
    },
    {
        "no", "NO", "Norwegian", "Norsk", "挪威语", "no",
        "VRChat, avatar, verden, instans, fullbody, relog, mute, Discord",
        "whisper-large-v3-turbo-q8_0",
        "Hei, hyggelig å møte deg!",
        false,
    },
    {
        "da", "DA", "Danish", "Dansk", "丹麦语", "da",
        "VRChat, avatar, verden, instans, fullbody, relog, mute, Discord",
        "parakeet-tdt-0.6b-v3-q8",
        "Hej, rart at møde dig!",
        false,
    },
    {
        "cs", "CS", "Czech", "Čeština", "捷克语", "cs",
        "VRChat, avatar, svět, instance, fullbody, relog, mute, Discord",
        "parakeet-tdt-0.6b-v3-q8",
        "Ahoj, rád tě poznávám!",
        false,
    },
    {
        "hu", "HU", "Hungarian", "Magyar", "匈牙利语", "hu",
        "VRChat, avatár, világ, szoba, fullbody, mute, Discord",
        "parakeet-tdt-0.6b-v3-q8",
        "Szia, örülök, hogy megismertelek!",
        false,
    },
    {
        "ro", "RO", "Romanian", "Română", "罗马尼亚语", "ro",
        "VRChat, avatar, lume, instanță, fullbody, mute, Discord",
        "parakeet-tdt-0.6b-v3-q8",
        "Salut, îmi pare bine să te cunosc!",
        false,
    },
    {
        "el", "EL", "Greek", "Ελληνικά", "希腊语", "el",
        "VRChat, avatar, κόσμος, δωμάτιο, fullbody, mute, Discord",
        "parakeet-tdt-0.6b-v3-q8",
        "Γεια σου, χάρηκα που σε γνώρισα!",
        true,
    },
    {
        "ar", "AR", "Arabic", "العربية", "阿拉伯语", "ar",
        "VRChat, أفاتار, عالم, غرفة, Discord",
        "whisper-large-v3-turbo-q8_0",
        "مرحبا، تشرفت بمعرفتك!",
        true,
    },
    {
        "hi", "HI", "Hindi", "हिन्दी", "印地语", "hi",
        "VRChat, अवतार, वर्ल्ड, रूम, Discord",
        "whisper-large-v3-turbo-q8_0",
        "नमस्ते, आपसे मिलकर अच्छा लगा!",
        true,
    },
    {
        "he", "HE", "Hebrew", "עברית", "希伯来语", "he",
        "VRChat, אווטאר, עולם, חדר, Discord",
        "whisper-large-v3-turbo-q8_0",
        "שלום, נעים להכיר!",
        true,
    },
}};

} // namespace

std::span<const LanguageSpec> supported_languages() noexcept
{
    return k_languages;
}

const LanguageSpec& find_language(std::string_view code) noexcept
{
    for (const auto& l : k_languages) {
        if (l.code == code) { return l; }
    }
    return k_languages[0];
}

int find_language_index(std::string_view code) noexcept
{
    for (std::size_t i = 0; i < k_languages.size(); ++i) {
        if (k_languages[i].code == code) { return static_cast<int>(i); }
    }
    return 0;
}

std::string_view recommended_local_llm_for_pair(std::string_view lang_a, std::string_view lang_b) noexcept
{
    if (lang_a == "ja" || lang_b == "ja") {
        return "plamo-3-translate-2b-q4";
    }
    return "hymt3-1.8b-q4";
}

} // namespace vrctt::core
