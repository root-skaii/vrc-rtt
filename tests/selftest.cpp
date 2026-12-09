#include "asr/hallucination_filter.hpp"
#include "asr/qwen_asr_engine.hpp"
#include "asr/sherpa_engine.hpp"
#include "asr/vad_segmenter.hpp"
#include "asr/whisper_engine.hpp"
#include "audio/flight_recorder.hpp"
#include "audio/noise_suppressor.hpp"
#include "audio/resampler.hpp"
#include "audio/tts_engine.hpp"
#include "audio/wasapi_capture.hpp"
#include "core/archive.hpp"
#include "core/bzip2/bzlib.h"
#include "core/env.hpp"
#include "core/glossary.hpp"
#include "core/json.hpp"
#include "core/languages.hpp"
#include "core/models.hpp"
#include "core/paths.hpp"
#include "core/settings.hpp"
#include "core/sysinfo.hpp"
#include "core/text.hpp"
#include "core/vr_overlay_logic.hpp"
#include "osc/osc_packet.hpp"
#include "osc/osc_query.hpp"
#include "osc/vrchat_osc.hpp"
#include "pipeline/coordinator.hpp"
#include "platform/screen_bounds.hpp"
#include "translate/deepl_translator.hpp"
#include "translate/google_translator.hpp"
#include "translate/llama_server_mgr.hpp"
#include "translate/openai_translator.hpp"
#include "translate/prompt_builder.hpp"
#include "strata/backend/openvr.hpp"

#include <windows.h>
#include <objbase.h>

#include <cmath>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_failed = 0;

#define CHECK(cond)                                                                                   \
    do {                                                                                              \
        if (!(cond)) {                                                                                \
            std::fprintf(stderr, "FAIL (%s:%d): %s\n", __FILE__, __LINE__, #cond);                    \
            ++g_failed;                                                                               \
        }                                                                                             \
    } while (false)

void test_utf8_and_chatbox_split()
{
    using namespace vrctt::core;
    CHECK(text::utf8_char_count("こんにちは") == 5);
    CHECK(text::utf8_char_count("Привет") == 6);
    CHECK(text::utf8_truncate_chars("こんにちは世界", 5) == "こんにちは");

    std::string long_ja;
    for (int i = 0; i < 40; ++i) { long_ja += "今日はいい天気ですね。"; } // 440 chars
    const auto chunks = text::split_chatbox_chunks(long_ja, 144, 3);
    CHECK(chunks.size() == 3);
    CHECK(chunks[0].starts_with("[1/3] "));
    CHECK(chunks[2].starts_with("[3/3] "));
    for (const auto& c : chunks) {
        CHECK(text::utf8_char_count(c) <= 144);
    }

    const std::string p1 = vrctt::osc::format_chatbox_payload("こんにちは", "Привет", ChatboxFormat::ja_only);
    CHECK(p1 == "こんにちは");
    const std::string p2 = vrctt::osc::format_chatbox_payload("こんにちは", "Привет", ChatboxFormat::ja_and_ru);
    CHECK(p2 == "こんにちは\n(Привет)");

    // Invalid / mid-character truncated UTF-8 bytes from Whisper max_tokens cutoffs must sanitize cleanly
    const std::string bad_utf8 = "ネギ\xe3\x83";
    CHECK(text::sanitize_utf8(bad_utf8) == "ネギ");
    CHECK(text::sanitize_utf8("abc\x80\xff def") == "abc def");
}

void test_json_and_resilient()
{
    using namespace vrctt::core;
    const auto j = Json::parse(R"({"msg":"Привет \u3053\u3093\u306b\u3061\u306f","n":42,"ok":true,"arr":[1,2]})");
    CHECK(j.has_value());
    CHECK(j->find("msg")->as_string() == "Привет こんにちは");
    CHECK(j->find("n")->as_int() == 42);
    CHECK(j->find("ok")->as_bool() == true);
    CHECK(j->find("arr")->as_array()->size() == 2);

    const auto r = Json::parse_resilient("<think>reasoning...</think>\n```json\n{\"text\":\"ok\"}\n```");
    CHECK(r.has_value());
    CHECK(r->find("text")->as_string() == "ok");

    Json dirty_obj = Json::object();
    dirty_obj.set("content", std::string{"テスト\xe3\x83"});
    const std::string dumped = dirty_obj.dump(false);
    CHECK(dumped == R"({"content":"テスト"})");
}

void test_osc_roundtrip()
{
    using namespace vrctt::osc;
    const auto pkt = encode_chatbox_input("おはよう！", true, false);
    std::vector<OscMessage> msgs;
    CHECK(decode_packet(pkt, msgs));
    CHECK(msgs.size() == 1);
    CHECK(msgs[0].address == "/chatbox/input");
    CHECK(msgs[0].args.size() == 3);
    CHECK(std::get<std::string>(msgs[0].args[0]) == "おはよう！");
    CHECK(std::get<bool>(msgs[0].args[1]) == true);
    CHECK(std::get<bool>(msgs[0].args[2]) == false);

    const auto typ = encode_chatbox_typing(true);
    msgs.clear();
    CHECK(decode_packet(typ, msgs));
    CHECK(msgs.size() == 1);
    CHECK(msgs[0].address == "/chatbox/typing");
    CHECK(std::get<bool>(msgs[0].args[0]) == true);

    const OscArg mute_args[1] = {true};
    const auto mute_pkt = encode_message("/avatar/parameters/MuteSelf", mute_args);
    msgs.clear();
    CHECK(decode_packet(mute_pkt, msgs));
    CHECK(msgs[0].address == "/avatar/parameters/MuteSelf");
    CHECK(std::get<bool>(msgs[0].args[0]) == true);
}

void test_resampler_and_vad()
{
    using namespace vrctt::audio;
    SincResampler rs;
    rs.configure(48000, 16000);
    std::vector<float> in(4800); // 100 ms of 440 Hz sine
    for (std::size_t i = 0; i < in.size(); ++i) {
        in[i] = 0.25f * std::sin(2.0f * 3.1415926f * 440.0f * static_cast<float>(i) / 48000.0f);
    }
    std::vector<float> out;
    rs.process(in, out);
    CHECK(out.size() >= 1500 && out.size() <= 1650);
    const auto lv = measure_levels(out);
    CHECK(lv.rms > 0.12f && lv.peak < 0.35f);

    HighPassFilter hpf;
    hpf.configure(16000.0f, 80.0f);
    std::vector<float> dc(1600, 0.5f);
    hpf.process_inplace(dc);
    CHECK(std::abs(dc.back()) < 0.05f);

    // Test VadSegmenter pre-roll + silence endpointing
    vrctt::asr::VadSegmenter seg;
    int                       starts     = 0;
    std::vector<std::vector<float>> completed;
    vrctt::asr::VadParams vp{};
    vp.threshold      = 0.5f;
    vp.min_speech_ms  = 96;
    vp.min_silence_ms = 128;
    vp.pre_roll_ms    = 128;
    vp.emit_partials  = false;

    seg.configure(vp, {
        .evaluate_probs = [](std::span<const float> s, std::vector<float>& probs) {
            const std::size_t nw = s.size() / 512;
            probs.resize(nw);
            for (std::size_t i = 0; i < nw; ++i) {
                const auto w = measure_levels(s.subspan(i * 512, 512));
                probs[i]     = w.rms > 0.05f ? 0.95f : 0.02f;
            }
        },
        .reset_vad_state       = [] {},
        .on_speech_start       = [&] { ++starts; },
        .on_partial_audio      = {},
        .on_utterance_complete = [&](std::vector<float> u) { completed.push_back(std::move(u)); },
    });

    std::vector<float> silence(512 * 6, 0.0f);
    std::vector<float> speech(512 * 8, 0.15f);
    seg.push_samples(silence);
    seg.push_samples(speech);
    seg.push_samples(silence);
    CHECK(starts == 1);
    CHECK(completed.size() == 1);
    CHECK(completed[0].size() >= 512 * 8); // Includes pre-roll
}

void test_hallucination_and_prompts()
{
    const auto g = vrctt::core::Glossary::defaults();
    const auto f1 = vrctt::asr::filter_asr_output("  ご視聴ありがとうございました。 ", 0.2f, g.blocked_hallucinations);
    CHECK(!f1.keep);

    const auto f2 = vrctt::asr::filter_asr_output("ああああああああああ", 0.1f, g.blocked_hallucinations);
    CHECK(!f2.keep);

    const auto f3 = vrctt::asr::filter_asr_output("[Music]", 0.1f, g.blocked_hallucinations);
    CHECK(!f3.keep);

    const auto f4 = vrctt::asr::filter_asr_output("Привет, как дела?", 0.1f, g.blocked_hallucinations);
    CHECK(f4.keep && f4.cleaned_text == "Привет, как дела?");

    const auto f5 = vrctt::asr::filter_asr_output("дисклеймер!", 0.1f, {"Дисклеймер"});
    CHECK(!f5.keep);

    const auto p = vrctt::translate::parse_translation_output("<think>hmm</think>\nT: 元気だよ！\nC: Genki da yo! | Я в порядке!");
    CHECK(p.translation == "元気だよ！");
    CHECK(p.reading_or_check == "Genki da yo! | Я в порядке!");

    vrctt::core::Settings s;
    const auto msgs = vrctt::translate::build_chat_messages(
        {vrctt::core::UtteranceDirection::outgoing_ru_to_ja, "Привет", {}}, s, g, false);
    CHECK(msgs.is_array() && msgs.as_array()->size() == 2);

    // PLaMo 3 Translate native prompt formatting (RU->JA includes form, JA->RU omits form)
    s.tone = vrctt::core::TonePreset::casual;
    const auto p3_ja = vrctt::translate::build_plamo3_messages(
        {vrctt::core::UtteranceDirection::outgoing_ru_to_ja, "Привет!", {}}, s, g);
    CHECK(p3_ja.is_array() && p3_ja.as_array()->size() == 2);
    const std::string p3_ja_sys{(*p3_ja.as_array())[0].find("content")->as_string()};
    CHECK(p3_ja_sys.starts_with("[plamo-translate]\n"));
    CHECK(p3_ja_sys.find("source_lang=ru") != std::string::npos);
    CHECK(p3_ja_sys.find("target_lang=ja") != std::string::npos);
    CHECK(p3_ja_sys.find("form=plain") != std::string::npos);
    CHECK((*p3_ja.as_array())[1].find("content")->as_string() == "Привет!");

    const auto p3_ru = vrctt::translate::build_plamo3_messages(
        {vrctt::core::UtteranceDirection::incoming_ja_to_ru, "こんにちは", {}}, s, g);
    CHECK(p3_ru.is_array() && p3_ru.as_array()->size() == 2);
    const std::string p3_ru_sys{(*p3_ru.as_array())[0].find("content")->as_string()};
    CHECK(p3_ru_sys.find("source_lang=ja") != std::string::npos);
    CHECK(p3_ru_sys.find("target_lang=ru") != std::string::npos);
    CHECK(p3_ru_sys.find("form=") == std::string::npos);

    // Conditional PLaMo 3 glossary injection (prevents unused rules from triggering subword collisions)
    CHECK(p3_ja_sys.find("glossary=") == std::string::npos);
    CHECK(p3_ru_sys.find("glossary=") == std::string::npos);

    const auto p3_win = vrctt::translate::build_plamo3_messages(
        {vrctt::core::UtteranceDirection::outgoing_ru_to_ja, "ну я имею в виду не форточка, а за окном.", {}}, s, g);
    const std::string p3_win_sys{(*p3_win.as_array())[0].find("content")->as_string()};
    CHECK(p3_win_sys.find("glossary=окно => 窓") != std::string::npos);
    CHECK(p3_win_sys.find("フルトラ") == std::string::npos);
    CHECK(p3_win_sys.find("お砂糖") == std::string::npos);

    const auto p3_mute_ok = vrctt::translate::build_plamo3_messages(
        {vrctt::core::UtteranceDirection::outgoing_ru_to_ja, "ты в муте сидишь", {}}, s, g);
    CHECK((*p3_mute_ok.as_array())[0].find("content")->as_string().find("glossary=мут => ミュート") != std::string::npos);

    const auto p3_mute_no = vrctt::translate::build_plamo3_messages(
        {vrctt::core::UtteranceDirection::outgoing_ru_to_ja, "какой-то мутный тип", {}}, s, g);
    CHECK((*p3_mute_no.as_array())[0].find("content")->as_string().find("ミュート") == std::string::npos);

    const auto p3_osatou = vrctt::translate::build_plamo3_messages(
        {vrctt::core::UtteranceDirection::incoming_ja_to_ru, "お砂糖がいるんだ", {}}, s, g);
    const std::string p3_osatou_sys{(*p3_osatou.as_array())[0].find("content")->as_string()};
    CHECK(p3_osatou_sys.find("glossary=お砂糖 => VR-пара") != std::string::npos);

    const std::string ru_hint = vrctt::translate::build_asr_hint("ru", g);
    CHECK(ru_hint.find("ВРЧ-пара") == std::string::npos);
    CHECK(ru_hint.find("молчуны") == std::string::npos);
    CHECK(ru_hint.find("окно") != std::string::npos);

    CHECK(vrctt::core::normalize_asr_text("не сидеть в ВРЧате.", "ru", g) == "не сидеть в VRChat.");
    CHECK(vrctt::core::normalize_asr_text("код ВРЧата", "ru", g) == "код VRChat");
    CHECK(vrctt::core::normalize_asr_text("ВРЧ-пара", "ru", g) == "VRChat");
    CHECK(vrctt::core::normalize_asr_text("ВРЧ-то", "ru", g) == "VRChat");
    CHECK(vrctt::core::normalize_asr_text("ВРЧ-", "ru", g) == "VRChat");
    CHECK(vrctt::core::normalize_asr_text("виарчат крут", "ru", g) == "VRChat крут");
    CHECK(vrctt::core::normalize_asr_text("у меня фулл трек", "ru", g) == "у меня фуллтрек");
    CHECK(vrctt::core::normalize_asr_text("написал в чат", "ru", g) == "написал в чат");

    // Multi-char, syllable, and laugh/noise Whisper hallucination filtering
    CHECK(!vrctt::asr::filter_asr_output("スラスラスラスラスラスラ", 0.1f, g.blocked_hallucinations).keep);
    CHECK(!vrctt::asr::filter_asr_output("うんうんうんうんうん", 0.1f, g.blocked_hallucinations).keep);
    CHECK(!vrctt::asr::filter_asr_output("チル, チル, チル, チル, チル", 0.1f, g.blocked_hallucinations).keep);
    CHECK(!vrctt::asr::filter_asr_output("私は、 私は、 私は、 私は、 私は", 0.1f, g.blocked_hallucinations).keep);
    CHECK(!vrctt::asr::filter_asr_output("エラモテル エラモテル エラモテル エラモテル", 0.1f, g.blocked_hallucinations).keep);
    CHECK(!vrctt::asr::filter_asr_output("シュシュシュシュシュシュ", 0.1f, g.blocked_hallucinations).keep);
    CHECK(!vrctt::asr::filter_asr_output("ふっふっふっふっふっ", 0.1f, g.blocked_hallucinations).keep);
    CHECK(!vrctt::asr::filter_asr_output("笑", 0.1f, g.blocked_hallucinations).keep);
    CHECK(!vrctt::asr::filter_asr_output("ん", 0.1f, g.blocked_hallucinations).keep);
    CHECK(!vrctt::asr::filter_asr_output("Hmm.", 0.1f, g.blocked_hallucinations).keep);
    CHECK(!vrctt::asr::filter_asr_output("hehehehe", 0.1f, g.blocked_hallucinations).keep);
    CHECK(!vrctt::asr::filter_asr_output("ああああ", 0.1f, g.blocked_hallucinations).keep);
    CHECK(!vrctt::asr::filter_asr_output("フラー", 0.6f, g.blocked_hallucinations, -1.2f).keep);
    // Genuine speech before a runaway tail is preserved with tail removed; legitimate repeats (2x) are kept
    const auto tail_clean = vrctt::asr::filter_asr_output(
        "ウィンドウズはウィンドウズだし窓は窓のはずなんだけどねぇふぁふぁふぁふぁふぁふぁふぁ", 0.1f, g.blocked_hallucinations);
    CHECK(tail_clean.keep && tail_clean.cleaned_text == "ウィンドウズはウィンドウズだし窓は窓のはずなんだけどねぇ");
    CHECK(vrctt::asr::filter_asr_output("うん", 0.1f, g.blocked_hallucinations, -0.2f).keep);
    CHECK(vrctt::asr::filter_asr_output("こう見えてめちゃくちゃめちゃくちゃな発言だったらさ", 0.1f, g.blocked_hallucinations).keep);

    // PLaMo 3 Easy Japanese (ja-easy without form=) & sanitized context history
    vrctt::core::Settings easy_s;
    easy_s.tone = vrctt::core::TonePreset::easy_ja;
    const std::vector<vrctt::translate::ContextTurn> noisy_hist = {
        {vrctt::core::UtteranceDirection::outgoing_ru_to_ja, "старое", "[Error: HTTP 400]"},
        {vrctt::core::UtteranceDirection::incoming_ja_to_ru, "最初", "Первое старое"},
        {vrctt::core::UtteranceDirection::incoming_ja_to_ru, "次", "Второе важное"},
        {vrctt::core::UtteranceDirection::incoming_ja_to_ru, "最新", "Третье свежее"},
    };
    const auto p3_easy = vrctt::translate::build_plamo3_messages(
        {vrctt::core::UtteranceDirection::outgoing_ru_to_ja, "Ну вот <|plamo:test", noisy_hist}, easy_s, g);
    CHECK(p3_easy.is_array() && p3_easy.as_array()->size() == 2);
    const std::string p3_easy_sys{(*p3_easy.as_array())[0].find("content")->as_string()};
    CHECK(p3_easy_sys.find("target_lang=ja-easy") != std::string::npos);
    CHECK(p3_easy_sys.find("form=") == std::string::npos);
    CHECK(p3_easy_sys.find("[Error:") == std::string::npos);
    CHECK(p3_easy_sys.find("Первое старое") == std::string::npos);
    CHECK(p3_easy_sys.find("Второе важное") != std::string::npos);
    CHECK(p3_easy_sys.find("Третье свежее") != std::string::npos);
    CHECK(p3_easy_sys.find("VRChat live voice chat context") == std::string::npos);
    CHECK(std::string{(*p3_easy.as_array())[1].find("content")->as_string()}.find("<|plamo:") == std::string::npos);

    // Multi-language prompt scoping: EN -> KO ignores RU <-> JA rules and picks EN -> KO rule
    vrctt::core::Settings en_ko;
    en_ko.my_language     = "en";
    en_ko.target_language = "ko";
    en_ko.tone            = vrctt::core::TonePreset::casual;
    en_ko.gender          = vrctt::core::SpeakerGender::male;
    auto g2 = g;
    g2.entries.push_back({"en", "ko", "instance", "인스턴스", true, false, true});
    const auto en_ko_msgs = vrctt::translate::build_chat_messages(
        {vrctt::core::UtteranceDirection::outgoing, "join instance", {}}, en_ko, g2, false);
    const std::string en_ko_sys{(*en_ko_msgs.as_array())[0].find("content")->as_string()};
    CHECK(en_ko_sys.find("- instance => 인스턴스") != std::string::npos);
    CHECK(en_ko_sys.find("фуллтрек") == std::string::npos);
    CHECK(en_ko_sys.find("タメ口") == std::string::npos);
    CHECK(en_ko_sys.find("Russian") == std::string::npos);
    CHECK(en_ko_sys.find("romanization") != std::string::npos);

    // JA -> EN uses general register rather than Japanese output rules (and skips romanization for EN)
    vrctt::core::Settings ja_en;
    ja_en.my_language     = "ja";
    ja_en.target_language = "en";
    ja_en.tone            = vrctt::core::TonePreset::casual;
    ja_en.gender          = vrctt::core::SpeakerGender::female;
    const auto ja_en_msgs = vrctt::translate::build_chat_messages(
        {vrctt::core::UtteranceDirection::outgoing, "こんにちは", {}}, ja_en, g2, false);
    const std::string ja_en_sys{(*ja_en_msgs.as_array())[0].find("content")->as_string()};
    CHECK(ja_en_sys.find("タメ口") == std::string::npos);
    CHECK(ja_en_sys.find("Russian") == std::string::npos);
    CHECK(ja_en_sys.find("romanization") == std::string::npos);
    CHECK(ja_en_sys.find("short Japanese meaning back-check") != std::string::npos);

    // Tone prompt differentiation for non-JA targets (e.g. RU -> ZH): Casual, Polite, Simple produce distinct prompts
    {
        vrctt::core::Settings ru_zh;
        ru_zh.my_language     = "ru";
        ru_zh.target_language = "zh";
        ru_zh.tone            = vrctt::core::TonePreset::polite;
        const auto m_pol = vrctt::translate::build_chat_messages(
            {vrctt::core::UtteranceDirection::outgoing, "Слушай, чел, объясни", {}}, ru_zh, g2, false);
        const std::string sys_pol{(*m_pol.as_array())[0].find("content")->as_string()};
        const std::string usr_pol{(*m_pol.as_array())[1].find("content")->as_string()};
        CHECK(sys_pol.find("您") != std::string::npos);
        CHECK(sys_pol.find("Rewrite any slang") != std::string::npos);
        CHECK(usr_pol.find("polite, respectful") != std::string::npos);

        ru_zh.tone = vrctt::core::TonePreset::easy_ja;
        const auto m_sim = vrctt::translate::build_chat_messages(
            {vrctt::core::UtteranceDirection::outgoing, "Слушай, чел, объясни", {}}, ru_zh, g2, false);
        const std::string sys_sim{(*m_sim.as_array())[0].find("content")->as_string()};
        const std::string usr_sim{(*m_sim.as_array())[1].find("content")->as_string()};
        CHECK(sys_sim.find("Simplify all slang") != std::string::npos);
        CHECK(usr_sim.find("very simple, short") != std::string::npos);
    }

    // HY-MT1.5 native prompt formatting: ZH<->RU Chinese templates, non-ZH English template, glossary & context
    {
        vrctt::core::Settings zh_ru;
        zh_ru.my_language     = "ru";
        zh_ru.target_language = "zh";
        auto g_zh             = g;
        g_zh.entries.push_back({"ru", "zh", "фуллтрек", "全身追踪", true, false, true});
        g_zh.entries.push_back({"ru", "zh", "аватар", "模型", true, false, true});

        const auto hm_ru_zh = vrctt::translate::build_hymt15_messages(
            {vrctt::core::UtteranceDirection::outgoing, "у меня фуллтрек сломался", {}}, zh_ru, g_zh);
        CHECK(hm_ru_zh.is_array() && hm_ru_zh.as_array()->size() == 1);
        CHECK((*hm_ru_zh.as_array())[0].find("role")->as_string() == "user");
        const std::string p_ru_zh{(*hm_ru_zh.as_array())[0].find("content")->as_string()};
        CHECK(p_ru_zh.find("参考下面的翻译：\nфуллтрек 翻译成 全身追踪\n") != std::string::npos);
        CHECK(p_ru_zh.find("模型") == std::string::npos);
        CHECK(p_ru_zh.find("将以下文本翻译为中文，注意只需要输出翻译后的结果，不要额外解释：") != std::string::npos);
        CHECK(p_ru_zh.find("у меня фуллтрек сломался") != std::string::npos);

        const std::vector<vrctt::translate::ContextTurn> zh_hist = {
            {vrctt::core::UtteranceDirection::outgoing, "старая фраза", "[Error: timeout]"},
            {vrctt::core::UtteranceDirection::incoming, "你好呀", "Привет"},
            {vrctt::core::UtteranceDirection::incoming, "你今天玩什么世界？", "В каком ты сегодня мире?"},
            {vrctt::core::UtteranceDirection::outgoing, "Я только зашёл", "我刚进来"},
        };
        const auto hm_zh_ru = vrctt::translate::build_hymt15_messages(
            {vrctt::core::UtteranceDirection::incoming, "我也是全身追踪玩家", zh_hist}, zh_ru, g_zh);
        CHECK(hm_zh_ru.is_array() && hm_zh_ru.as_array()->size() == 1);
        const std::string p_zh_ru{(*hm_zh_ru.as_array())[0].find("content")->as_string()};
        CHECK(p_zh_ru.find("[Error:") == std::string::npos);
        CHECK(p_zh_ru.find("你好呀") == std::string::npos);
        CHECK(p_zh_ru.find("我刚进来") == std::string::npos);
        CHECK(p_zh_ru.find("参考上面的信息") == std::string::npos);
        CHECK(p_zh_ru.find("将以下文本翻译为俄语，注意只需要输出翻译后的结果，不要额外解释：") != std::string::npos);
        CHECK(p_zh_ru.find("全身追踪 翻译成 фуллтрек") != std::string::npos);

        vrctt::core::Settings ru_en;
        ru_en.my_language     = "ru";
        ru_en.target_language = "en";
        const auto hm_ru_en = vrctt::translate::build_hymt15_messages(
            {vrctt::core::UtteranceDirection::outgoing, "Привет всем!", {}}, ru_en, g_zh);
        CHECK(hm_ru_en.is_array() && hm_ru_en.as_array()->size() == 1);
        const std::string p_ru_en{(*hm_ru_en.as_array())[0].find("content")->as_string()};
        CHECK(p_ru_en.find("Translate the following segment into English, without additional explanation.") != std::string::npos);
        CHECK(p_ru_en.find("将以下文本翻译为") == std::string::npos);
    }

    // Legacy glossary.json migration check
    const auto tmp_path = (std::filesystem::temp_directory_path() / "vrc_rtt_legacy_glossary_test.json").string();
    {
        FILE* lf = nullptr;
        fopen_s(&lf, tmp_path.c_str(), "wb");
        CHECK(lf != nullptr);
        if (lf) {
            constexpr std::string_view legacy =
                R"({"entries":[{"term":"фуллтрек","ja":"フルトラ","ru":"фуллтрек","enabled":true},{"term":"お砂糖","ja":"お砂糖","ru":"ВРЧ-пара","enabled":true}]})";
            std::fwrite(legacy.data(), 1, legacy.size(), lf);
            std::fclose(lf);
        }
    }
    vrctt::core::Glossary migrated;
    CHECK(migrated.load(tmp_path));
    std::error_code rem_ec;
    std::filesystem::remove(tmp_path, rem_ec);
    CHECK(vrctt::core::normalize_asr_text("в ВРЧате", "ru", migrated) == "в VRChat");
    CHECK(vrctt::translate::build_asr_hint("ru", migrated).find("ВРЧ-пара") == std::string::npos);
}

void test_env_mask_and_models()
{
    CHECK(vrctt::core::mask_secret("") == "(not set)");
    CHECK(vrctt::core::mask_secret("oc_1234567890abcd") == "oc_1...abcd");

    vrctt::core::Settings def;
    CHECK(def.prefer_vrchat_process_loopback == true);
    CHECK(def.allow_speaker_fallback == false);
    CHECK(def.chatbox_format == vrctt::core::ChatboxFormat::ja_only);

    vrctt::core::ModelManager mm;
    CHECK(mm.find("kotoba-whisper-v2.0-q5_0") == nullptr);
    CHECK(mm.find("kotoba-whisper-v2.0-f16") == nullptr);
    CHECK(mm.find("sherpa-gigaam-v4-ru-en") != nullptr);
    CHECK(mm.find("sherpa-gigaam-v4-ru-en")->supports_language("ru"));
    CHECK(!mm.find("sherpa-gigaam-v4-ru-en")->supports_language("ja"));
    CHECK(mm.find("sherpa-sensevoice-int8") != nullptr);
    CHECK(mm.find("sherpa-sensevoice-int8")->supports_language("ko"));
    CHECK(mm.find("sherpa-sensevoice-int8")->supports_language("zh"));
    CHECK(mm.find("qwen3-asr-0.6b-q8") != nullptr);
    CHECK(mm.find("qwen3-asr-0.6b-q8")->supports_language("ja"));
    CHECK(mm.find("qwen3-asr-0.6b-q8")->supports_language("ru"));
    CHECK(mm.find("qwen3-asr-1.7b-q8") != nullptr);

    // Universal language registry & pair-aware recommendations
    for (const auto& lang : vrctt::core::supported_languages()) {
        CHECK(!lang.code.empty());
        CHECK(!lang.short_code.empty());
        CHECK(!lang.name.empty());
        CHECK(!lang.zh_name.empty());
        CHECK(!lang.asr_hint.empty());
        CHECK(!lang.sample_phrase.empty());
        const auto* rec_asr = mm.find(lang.recommended_asr_id);
        CHECK(rec_asr != nullptr);
        if (rec_asr) {
            CHECK(rec_asr->supports_language(lang.code));
        }
    }
    for (const auto& entry : mm.catalog()) {
        if (entry.supported_lang.empty()) {
            CHECK(entry.tier_badge.find("RU/JA") == std::string::npos);
            CHECK(entry.description.find("RU & JA") == std::string::npos);
            CHECK(entry.description.find("RU<->JA") == std::string::npos);
            CHECK(entry.description.find("Russian & Japanese") == std::string::npos);
        }
    }
    CHECK(vrctt::core::find_language("ja").recommended_asr_id == "whisper-large-v3-turbo-q8_0");
    CHECK(vrctt::core::find_language("ru").recommended_asr_id == "parakeet-tdt-0.6b-v3-q8");
    CHECK(vrctt::core::find_language("en").recommended_asr_id == "parakeet-tdt-0.6b-v3-q8");
    CHECK(vrctt::core::recommended_local_llm_for_pair("ru", "ja") == "plamo-3-translate-2b-q4");
    CHECK(vrctt::core::recommended_local_llm_for_pair("ru", "en") == "hymt3-1.8b-q4");

    // Parakeet-TDT multi-language EU+RU scoping & new modern translation models
    CHECK(mm.find("parakeet-tdt-0.6b-v3-q8") != nullptr);
    if (const auto* pk = mm.find("parakeet-tdt-0.6b-v3-q8")) {
        CHECK(pk->supports_language("ru"));
        CHECK(pk->supports_language("en"));
        CHECK(pk->supports_language("de"));
        CHECK(!pk->supports_language("ja"));
        CHECK(!pk->supports_language("zh"));
        CHECK(!pk->supports_language("ko"));
        CHECK(!pk->is_single_language());
    }
    CHECK(mm.find("parakeet-tdt-0.6b-v3-q4") != nullptr);
    CHECK(mm.find("hymt3-1.8b-q4") != nullptr);
    CHECK(mm.find("hymt3-7b-q4") != nullptr);
    CHECK(mm.find("gemma-4-e2b-it-q4") != nullptr);

    // Multi-language SessionStore markdown export
    {
        vrctt::core::SessionStore ss;
        std::vector<vrctt::core::UtteranceRecord> recs(2);
        recs[0].dir             = vrctt::core::UtteranceDirection::outgoing;
        recs[0].source_text     = "Hello";
        recs[0].translated_text = "안녕하세요";
        recs[0].src_lang        = "en";
        recs[0].dst_lang        = "ko";
        recs[1].dir             = vrctt::core::UtteranceDirection::incoming;
        recs[1].source_text     = "반가워요";
        recs[1].translated_text = "Nice to meet you";
        recs[1].src_lang        = "ko";
        recs[1].dst_lang        = "en";
        const std::string md = ss.export_markdown(recs);
        CHECK(md.find("You (EN -> KO)") != std::string::npos);
        CHECK(md.find("VRChat (KO -> EN)") != std::string::npos);
        CHECK(md.find("RU -> JA") == std::string::npos);
    }

    // Separate RU / JA ASR routing helper
    vrctt::core::Settings split_s;
    CHECK(split_s.my_language == "ru" && split_s.target_language == "ja");
    CHECK(split_s.effective_peer_asr_id() == split_s.active_whisper_id);
    split_s.active_whisper_id  = "whisper-turbo-ru-q8_0";
    split_s.active_peer_asr_id = "kotoba-whisper-v2.0-q5_0";
    CHECK(split_s.effective_peer_asr_id() == "kotoba-whisper-v2.0-q5_0");
    CHECK(!mm.extra_path_for_id("qwen3-asr-0.6b-q8").empty());
    CHECK(!mm.extra_path_for_id("qwen3-asr-1.7b-q8").empty());
    CHECK(mm.find("whisper-large-v3-q5_0") != nullptr);
    CHECK(mm.find("whisper-large-v3-turbo-q8_0") != nullptr);

    // Qwen3-ASR WAV Base64 encoder & output cleaner
    const float tiny_pcm[4] = {0.0f, 0.5f, -0.5f, 1.0f};
    const std::string wav_b64 = vrctt::asr::encode_pcm16k_wav_base64(tiny_pcm);
    CHECK(wav_b64.starts_with("UklGR")); // "RIFF" in base64
    CHECK(vrctt::asr::parse_qwen_asr_output("language Russian<asr_text>Привет, как дела?") == "Привет, как дела?");
    CHECK(vrctt::asr::parse_qwen_asr_output("<think>language Japanese</think>\nこんにちは！") == "こんにちは！");
    CHECK(vrctt::asr::parse_qwen_asr_output("language None").empty());
    CHECK(mm.find("silero-vad-v6") != nullptr);
    CHECK(mm.find("plamo-3-translate-0.8b-q4") != nullptr);
    CHECK(mm.find("plamo-3-translate-2b-q4") != nullptr);
    CHECK(mm.find("hymt3-1.8b-q4") != nullptr);
    CHECK(mm.find("gemma-4-e2b-it-q4") != nullptr);
    CHECK(mm.find("qwen3.5-4b-q4") != nullptr);
    CHECK(mm.find("hymt3-7b-q4") != nullptr);
    CHECK(mm.find("llama-runtime-cuda") != nullptr);
    // Removed bad / broken / superseded models must never reappear in the catalog.
    CHECK(mm.find("whisper-tiny-q5_1") == nullptr);
    CHECK(mm.find("whisper-base-q5_1") == nullptr);
    CHECK(mm.find("whisper-medium-en-q5_0") == nullptr);
    CHECK(mm.find("whisper-small-en-q5_1") == nullptr);
    CHECK(mm.find("whisper-turbo-de-q5_0") == nullptr);
    CHECK(mm.find("whisper-turbo-ru-q8_0") == nullptr);
    CHECK(mm.find("whisper-large-v3-ru-q5_0") == nullptr);
    CHECK(mm.find("whisper-large-v3-f16") == nullptr);
    CHECK(mm.find("whisper-large-v3-turbo-f16") == nullptr);
    CHECK(mm.find("whisper-medium-q8_0") == nullptr);
    CHECK(mm.find("whisper-medium-q5_0") == nullptr);
    CHECK(mm.find("sherpa-parakeet-ja-int8") == nullptr);
    CHECK(mm.find("sherpa-moonshine-ja") == nullptr);
    CHECK(mm.find("sherpa-moonshine-ko") == nullptr);
    CHECK(mm.find("sherpa-moonshine-zh") == nullptr);
    CHECK(mm.find("sherpa-moonshine-en") == nullptr);
    CHECK(mm.find("sherpa-gigaam-v3-ru") == nullptr);
    CHECK(mm.find("plamo-3-translate-8b-q4") == nullptr);
    CHECK(mm.find("hymt3-1.8b-q8") == nullptr);
    CHECK(mm.find("hymt3-30b-a3b-q4") == nullptr);
    CHECK(mm.find("tiny-aya-global-q4") == nullptr);
    CHECK(mm.find("qwen3.5-0.8b-q4") == nullptr);
    CHECK(mm.find("qwen3.5-2b-q4") == nullptr);
    CHECK(mm.find("qwen3.5-9b-q4") == nullptr);
    CHECK(mm.find("translategemma-4b-q4") == nullptr);
    CHECK(mm.find("translategemma-12b-q4") == nullptr);
    CHECK(mm.find("seed-x-ppo-7b-q4") == nullptr);
    CHECK(mm.find("tower-plus-9b-q4") == nullptr);
    CHECK(mm.find("hymt-1.8b-q4") == nullptr);
    CHECK(mm.find("hymt-7b-q4") == nullptr);
    CHECK(mm.find("tts-vits-zh-aishell3") == nullptr);
    CHECK(mm.find("tts-pocket-en-int8") == nullptr);
    CHECK(mm.find("tts-zipvoice-zh-en-int8") == nullptr);
    CHECK(mm.find("tts-piper-zh-xiaoya-int8") == nullptr);
    CHECK(mm.find("tts-vits-zh-bronya") == nullptr);
    CHECK(mm.find("tts-melo-zh-en") != nullptr);
    CHECK(mm.find("voicevox-engine") != nullptr);
    CHECK(mm.find("gptsovits-engine") != nullptr);
    CHECK(mm.find("fish-speech-engine") != nullptr);

    // Parallel HTTP Range downloader helpers
    CHECK(vrctt::core::parse_content_range_total("bytes 0-0/1903367709") == 1903367709ULL);
    CHECK(vrctt::core::parse_content_range_total("bytes 0-0/*") == 0ULL);
    CHECK(vrctt::core::parse_content_range_total("invalid") == 0ULL);
    {
        const auto ch = vrctt::core::compute_download_chunks(10ULL * 1024ULL * 1024ULL + 123ULL, 4u * 1024u * 1024u);
        CHECK(ch.size() == 3);
        CHECK(ch[0].first == 0ULL && ch[0].second == 4ULL * 1024ULL * 1024ULL - 1ULL);
        CHECK(ch[1].first == 4ULL * 1024ULL * 1024ULL && ch[1].second == 8ULL * 1024ULL * 1024ULL - 1ULL);
        CHECK(ch[2].first == 8ULL * 1024ULL * 1024ULL && ch[2].second == 10ULL * 1024ULL * 1024ULL + 122ULL);
        CHECK(vrctt::core::compute_download_chunks(0, 4096).empty());
    }

    // Regression tests: Cyrillic T:/C: homoglyphs & HY-MT3 source_lang_override
    {
        const auto p_cyr = vrctt::translate::parse_translation_output("Т: Привет!\nС: privet | hello");
        CHECK(p_cyr.translation == "Привет!");
        CHECK(p_cyr.reading_or_check == "privet | hello");
        const auto p_fw = vrctt::translate::parse_translation_output("T：こんにちは\nC：konnichiwa");
        CHECK(p_fw.translation == "こんにちは");
        CHECK(p_fw.reading_or_check == "konnichiwa");

        vrctt::core::Settings hm_s;
        hm_s.my_language     = "ru";
        hm_s.target_language = "ja";
        vrctt::core::Glossary hm_g;
        const auto hm_ov = vrctt::translate::build_hymt15_messages(
            {vrctt::core::UtteranceDirection::incoming, "你好", {}, "zh"}, hm_s, hm_g);
        const std::string hm_ov_txt{(*hm_ov.as_array())[0].find("content")->as_string()};
        CHECK(hm_ov_txt.find("将以下文本翻译为俄语") != std::string::npos);
    }
    CHECK(mm.status_for("silero-vad-v6").state == vrctt::core::DownloadState::idle);
    CHECK(mm.active_downloads().empty());

    // Regression test: Clear Feed / OSC / manual dispatch must never deadlock or crash on state_mu_
    vrctt::core::EnvConfig env;
    auto                   glossary = vrctt::core::Glossary::defaults();
    vrctt::pipeline::Coordinator coord{def, env, glossary, mm};
    coord.submit_manual_text("こんにちは", true);
    CHECK(coord.snapshot().items.size() == 1);
    CHECK(coord.snapshot().items[0].engine_name == "Direct JA");
    coord.clear_history();
    CHECK(coord.snapshot().items.empty());
    coord.clear_chatbox();

    // Multi-language direct target-script detection on quick-compose
    {
        vrctt::core::Settings s_ko = def;
        s_ko.my_language           = "en";
        s_ko.target_language       = "ko";
        vrctt::pipeline::Coordinator c_ko{s_ko, env, glossary, mm};
        c_ko.submit_manual_text("안녕하세요", true);
        CHECK(c_ko.snapshot().items.size() == 1);
        CHECK(c_ko.snapshot().items[0].engine_name == "Direct KO");
        CHECK(c_ko.snapshot().items[0].src_lang == "en");
        CHECK(c_ko.snapshot().items[0].dst_lang == "ko");
    }
    {
        vrctt::core::Settings s_en = def;
        s_en.my_language           = "ru";
        s_en.target_language       = "en";
        vrctt::pipeline::Coordinator c_en{s_en, env, glossary, mm};
        c_en.submit_manual_text("Hello VRChat!", true);
        CHECK(c_en.snapshot().items.size() == 1);
        CHECK(c_en.snapshot().items[0].engine_name == "Direct EN");
    }
    {
        vrctt::core::Settings s_zh_ja = def;
        s_zh_ja.my_language           = "zh";
        s_zh_ja.target_language       = "ja";
        vrctt::pipeline::Coordinator c_zj{s_zh_ja, env, glossary, mm};
        c_zj.submit_manual_text("こんにちは", true);
        CHECK(c_zj.snapshot().items.size() == 1);
        CHECK(c_zj.snapshot().items[0].engine_name == "Direct JA");
    }
}

void test_screen_bounds_clamping()
{
    using namespace vrctt::platform;

    // 1. Single monitor: even 1px outside must clamp flush to screen edges
    const ScreenRect single[] = {{0, 0, 1920, 1080}};
    {
        const ScreenRect r = clamp_rect_to_monitors({-20, -15, 400, 195}, single, true);
        CHECK(r.left == 0 && r.top == 0 && r.width() == 420 && r.height() == 210);
        CHECK(is_rect_fully_on_monitors(r, single));
    }
    {
        const ScreenRect r = clamp_rect_to_monitors({1700, 950, 2120, 1160}, single, true);
        CHECK(r.right == 1920 && r.bottom == 1080 && r.width() == 420 && r.height() == 210);
        CHECK(is_rect_fully_on_monitors(r, single));
    }

    // 2. Two equal side-by-side monitors: smooth crossing allowed, outer edges solid
    const ScreenRect dual[] = {{0, 0, 1920, 1080}, {1920, 0, 3840, 1080}};
    {
        const ScreenRect cross = clamp_rect_to_monitors({1750, 100, 2170, 310}, dual, true);
        CHECK(cross.left == 1750 && cross.top == 100 && cross.right == 2170 && cross.bottom == 310);
        CHECK(is_rect_fully_on_monitors(cross, dual));
    }
    {
        const ScreenRect top_cross = clamp_rect_to_monitors({1750, -30, 2170, 180}, dual, true);
        CHECK(top_cross.left == 1750 && top_cross.top == 0 && top_cross.right == 2170 && top_cross.bottom == 210);
        CHECK(is_rect_fully_on_monitors(top_cross, dual));
    }
    {
        const ScreenRect far_right = clamp_rect_to_monitors({3600, 100, 4020, 310}, dual, true);
        CHECK(far_right.right == 3840 && far_right.left == 3420);
        CHECK(is_rect_fully_on_monitors(far_right, dual));
    }

    // 3. Uneven / L-shaped monitors: cannot poke into dead-zone corner below shorter monitor
    const ScreenRect uneven[] = {{0, 0, 1920, 1080}, {1920, 200, 3200, 920}};
    {
        const ScreenRect dead_zone = clamp_rect_to_monitors({1800, 880, 2220, 1030}, uneven, true);
        CHECK(is_rect_fully_on_monitors(dead_zone, uneven));
        CHECK(dead_zone.width() == 420 && dead_zone.height() == 150);
    }
    {
        const ScreenRect ok_bridge = clamp_rect_to_monitors({1800, 400, 2220, 550}, uneven, true);
        CHECK(ok_bridge.left == 1800 && ok_bridge.top == 400);
        CHECK(is_rect_fully_on_monitors(ok_bridge, uneven));
    }

    // 4. Three monitors with negative left coordinates
    const ScreenRect triple[] = {{-1920, 0, 0, 1080}, {0, 0, 1920, 1080}, {1920, 0, 3840, 1080}};
    {
        const ScreenRect on_left = clamp_rect_to_monitors({-1200, 200, -780, 410}, triple, true);
        CHECK(on_left.left == -1200 && on_left.top == 200);
        const ScreenRect past_left = clamp_rect_to_monitors({-2050, 200, -1630, 410}, triple, true);
        CHECK(past_left.left == -1920 && past_left.width() == 420);
        CHECK(is_rect_fully_on_monitors(past_left, triple));
    }

    // 5. Saved on disconnected 2nd monitor -> snaps cleanly back onto remaining single monitor
    {
        const ScreenRect restored = clamp_rect_to_monitors({2500, 300, 2920, 510}, single, false);
        CHECK(restored.right == 1920 && restored.left == 1500 && restored.top == 300);
        CHECK(is_rect_fully_on_monitors(restored, single));
    }

    // 6. Resizing edge past screen stops flush at monitor edge
    {
        const ScreenRect sized = clamp_sizing_rect_to_monitors({1600, 200, 2050, 410}, 2 /*WMSZ_RIGHT*/, 260, 120, single);
        CHECK(sized.right <= 1920 && sized.width() >= 260);
        CHECK(is_rect_fully_on_monitors(sized, single));
    }
}

void test_process_loopback_probe()
{
    const auto sys = vrctt::core::probe_system_info();
    const bool direct_probe = vrctt::audio::probe_process_loopback_support();
    CHECK(sys.supports_process_loopback == direct_probe);

    // Must also succeed without deadlocking when invoked from an STA thread (like WinMain).
    bool sta_probe = false;
    std::jthread sta_thread{[&] {
        const HRESULT hr = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        sta_probe = vrctt::audio::probe_process_loopback_support();
        if (SUCCEEDED(hr)) { ::CoUninitialize(); }
    }};
    sta_thread.join();
    CHECK(sta_probe == direct_probe);
    // Headless Windows Server CI runners (e.g. GitHub Actions windows-2022) have Windows Audio stopped
    // with no active audio render endpoints, so process loopback correctly probes false there.
    const auto devs = vrctt::audio::enumerate_audio_devices();
    if (sys.os_build >= 19045 && !devs.render_devices.empty()) {
        CHECK(sys.supports_process_loopback);
    }
}

void test_s2t_recovery_and_isolation()
{
    using namespace vrctt;

    // 1. HighPassFilter recovers from NaN/Inf input without permanent filter poisoning
    {
        audio::HighPassFilter hpf;
        hpf.configure(16000.0f, 80.0f);
        std::vector<float> buf{std::numeric_limits<float>::quiet_NaN(),
                               std::numeric_limits<float>::infinity(),
                               0.25f, -0.25f, 0.25f, -0.25f};
        hpf.process_inplace(buf);
        for (float s : buf) { CHECK(std::isfinite(s)); }
        CHECK(std::abs(buf.back()) > 0.05f);
    }

    // 2. VadSegmenter recovers via energy fallback + state reset if neural VAD emits NaN probs
    {
        int vad_resets     = 0;
        int utterances     = 0;
        asr::VadSegmenter seg;
        asr::VadParams vp{};
        vp.threshold       = 0.48f;
        vp.min_speech_ms   = 96;
        vp.min_silence_ms  = 128;
        vp.max_speech_ms   = 4000;
        vp.pre_roll_ms     = 64;
        vp.emit_partials   = false;
        seg.configure(vp, {
            .evaluate_probs = [](std::span<const float> batch, std::vector<float>& probs) {
                const std::size_t n = batch.size() / asr::VadSegmenter::k_window_size;
                probs.assign(n, std::numeric_limits<float>::quiet_NaN());
            },
            .reset_vad_state       = [&] { ++vad_resets; },
            .on_speech_start       = nullptr,
            .on_partial_audio      = nullptr,
            .on_utterance_complete = [&](std::vector<float>) { ++utterances; },
        });

        std::vector<float> loud(16000 / 2, 0.0f);
        for (std::size_t i = 0; i < loud.size(); ++i) {
            loud[i] = 0.25f * std::sin(static_cast<float>(i) * 0.1f);
        }
        seg.push_samples(loud);
        seg.flush();
        CHECK(vad_resets >= 2);
        CHECK(utterances == 1);
    }

    // 3. Qwen3-ASR JSON parsing handles `--reasoning-format none` and `reasoning_content` fallback
    {
        std::string text, err;
        float       avg_lp = 0.0f;
        CHECK(asr::parse_qwen_chat_completion(
            R"({"choices":[{"message":{"content":"language Chinese<asr_text>你好世界"},"logprobs":{"content":[{"token":"language","logprob":0.0},{"token":" Chinese","logprob":0.0},{"token":"<asr_text>","logprob":0.0},{"token":"你好","logprob":-0.2},{"token":"世界","logprob":-0.6},{"token":"","logprob":-0.1}]}}]})",
            text, err, &avg_lp));
        CHECK(text == "你好世界");
        CHECK(std::abs(avg_lp - (-0.4f)) < 0.01f);

        // Chinese & Russian breath/filler artifacts and low-confidence 1-2 char hallucinations are dropped,
        // while confident normal short utterances are preserved.
        CHECK(!asr::filter_asr_output("呃。", 0.0f, {}, -0.05f).keep);
        CHECK(!asr::filter_asr_output("嗯。", 0.0f, {}, -0.05f).keep);
        CHECK(!asr::filter_asr_output("嘿嘿。", 0.0f, {}, -0.05f).keep);
        CHECK(!asr::filter_asr_output("а?", 0.0f, {}, -0.1f).keep);
        CHECK(!asr::filter_asr_output("上。", 0.0f, {}, -0.95f).keep);
        CHECK(asr::filter_asr_output("你好。", 0.0f, {}, -0.15f).keep);
        CHECK(asr::filter_asr_output("Да.", 0.0f, {}, -0.25f).keep);

        CHECK(asr::parse_qwen_chat_completion(
            R"({"choices":[{"message":{"content":"","reasoning_content":"language Russian<asr_text>Привет"}}]})", text, err));
        CHECK(text == "Привет");

        CHECK(asr::parse_qwen_chat_completion(
            R"({"choices":[{"message":{"content":"","reasoning_content":"language None"}}]})", text, err));
        CHECK(text.empty());

        CHECK(asr::qwen_forced_lang_name("ru") == "Russian");
        CHECK(asr::qwen_forced_lang_name("ja") == "Japanese");
        CHECK(asr::qwen_forced_lang_name("zh") == "Chinese");
        CHECK(asr::qwen_forced_lang_name("zh-tw") == "Chinese");
        CHECK(asr::qwen_forced_lang_name("en") == "English");
        CHECK(asr::qwen_forced_lang_name("auto").empty());
        CHECK(asr::qwen_forced_lang_name("").empty());

        // GBNF script grammar locks Russian strictly to Cyrillic (no Latin/CJK/Portuguese) and stays empty on auto
        const auto g_ru = asr::qwen_script_grammar("ru");
        CHECK(!g_ru.empty());
        CHECK(g_ru.find("а-яА-ЯёЁ") != std::string_view::npos);
        CHECK(g_ru.find("a-z") == std::string_view::npos);
        CHECK(!asr::qwen_script_grammar("ja").empty());
        CHECK(!asr::qwen_script_grammar("zh").empty());
        CHECK(!asr::qwen_script_grammar("en").empty());
        CHECK(asr::qwen_script_grammar("auto").empty());
        CHECK(asr::qwen_script_grammar("uk").empty());

        // Prefilled Qwen3-ASR response (where `<asr_text>` was in the prompt, so logprobs only cover generated tokens)
        {
            std::string pt, pe, pl;
            float       plp = 0.0f;
            CHECK(asr::parse_qwen_chat_completion(
                R"({"choices":[{"message":{"content":"language Russian<asr_text>Да."},"logprobs":{"content":[{"token":"Д","logprob":-0.5},{"token":"а","logprob":-0.3},{"token":".","logprob":-0.1},{"token":"","logprob":-0.01}]}}]})",
                pt, pe, &plp, &pl));
            CHECK(pt == "Да.");
            CHECK(pl == "ru");
            CHECK(std::abs(plp - (-0.3f)) < 0.01f);
        }

        CHECK(!asr::parse_qwen_chat_completion(R"({"choices":[]})", text, err));
        CHECK(!err.empty());
    }

    // 4. Per-stream ASR queue bounds partials and prevents unbounded final stalls
    {
        std::deque<pipeline::AsrJob> q;
        CHECK(pipeline::enqueue_bounded_asr_job(q, {core::UtteranceDirection::outgoing, {0.1f}, true}) ==
              pipeline::AsrEnqueueOutcome::queued);
        CHECK(pipeline::enqueue_bounded_asr_job(q, {core::UtteranceDirection::outgoing, {0.2f}, true}) ==
              pipeline::AsrEnqueueOutcome::queued);
        CHECK(pipeline::enqueue_bounded_asr_job(q, {core::UtteranceDirection::outgoing, {0.3f}, true}) ==
              pipeline::AsrEnqueueOutcome::dropped_partial_busy);
        CHECK(q.size() == 2);

        // Final utterance clears queued partials cleanly
        CHECK(pipeline::enqueue_bounded_asr_job(q, {core::UtteranceDirection::outgoing, {1.0f}, false}) ==
              pipeline::AsrEnqueueOutcome::queued);
        CHECK(q.size() == 1 && !q.front().is_partial && q.front().samples_16k[0] == 1.0f);

        // Saturating beyond max_finals (4) drops the oldest final rather than growing unboundedly
        for (float v : {2.0f, 3.0f, 4.0f}) {
            CHECK(pipeline::enqueue_bounded_asr_job(q, {core::UtteranceDirection::outgoing, {v}, false}) ==
                  pipeline::AsrEnqueueOutcome::queued);
        }
        CHECK(pipeline::enqueue_bounded_asr_job(q, {core::UtteranceDirection::outgoing, {5.0f}, false}) ==
              pipeline::AsrEnqueueOutcome::dropped_oldest_final);
        CHECK(q.size() == 4);
        CHECK(q.front().samples_16k[0] == 2.0f);
        CHECK(q.back().samples_16k[0] == 5.0f);
    }
}

void test_providers_and_presets()
{
    using namespace vrctt;

    // 1. Google Translate URL encoding & JSON response parsing
    CHECK(translate::url_encode_utf8("Hello world!") == "Hello%20world%21");
    CHECK(translate::url_encode_utf8("abc-_.~123") == "abc-_.~123");
    const std::string ru_enc = translate::url_encode_utf8("Привет");
    CHECK(ru_enc.find('%') != std::string::npos && ru_enc.size() > 12);

    const std::string g_json =
        R"([[["こんにちは、","Привет, ",null,null,10],["元気ですか？","как дела?",null,null,10]],null,"ru"])";
    CHECK(translate::parse_google_translate_response(g_json) == "こんにちは、元気ですか？");
    CHECK(translate::parse_google_translate_response("not json").empty());
    CHECK(translate::parse_google_translate_response("[]").empty());

    // 2. Alibaba DashScope regional endpoints & Qwen-MT payload structure
    CHECK(core::dashscope_base_url("intl") == "https://dashscope-intl.aliyuncs.com/compatible-mode/v1");
    CHECK(core::dashscope_base_url("cn") == "https://dashscope.aliyuncs.com/compatible-mode/v1");
    CHECK(core::dashscope_base_url("CN") == "https://dashscope.aliyuncs.com/compatible-mode/v1");

    core::Settings s;
    s.my_language     = "ru";
    s.target_language = "ja";
    s.tone            = core::TonePreset::casual;
    core::Glossary g;
    g.entries.push_back({"ru", "ja", "аватар", "アバター", true, false, true});
    g.entries.push_back({"en", "ko", "world", "월드", false, false, true});

    translate::TranslationRequest req{core::UtteranceDirection::outgoing, "Классный аватар!", {}};
    const core::Json              qmt = translate::build_qwen_mt_payload("qwen-mt-flash", req, s, g);
    CHECK(qmt.find("model") && qmt.find("model")->as_string() == "qwen-mt-flash");
    CHECK(qmt.find("messages") && qmt.find("messages")->is_array() && qmt.find("messages")->as_array()->size() == 1);
    const auto* tr_opts = qmt.find("translation_options");
    CHECK(tr_opts != nullptr);
    if (tr_opts) {
        CHECK(tr_opts->find("source_lang") && tr_opts->find("source_lang")->as_string() == "Russian");
        CHECK(tr_opts->find("target_lang") && tr_opts->find("target_lang")->as_string() == "Japanese");
        const auto* terms = tr_opts->find("terms");
        CHECK(terms != nullptr && terms->is_array() && terms->as_array()->size() == 1);
    }

    // 3. Language presets parse/serialize
    const auto presets = core::parse_language_presets("ru:ja, en:ko, ru:ja, badentry");
    CHECK(presets.size() == 2);
    CHECK(presets[0].my_lang == "ru" && presets[0].target_lang == "ja");
    CHECK(presets[1].my_lang == "en" && presets[1].target_lang == "ko");
    CHECK(core::serialize_language_presets(presets) == "ru:ja,en:ko");

    // 4. Settings & .env round-trip with new provider fields
    const auto tmp_dir  = std::filesystem::temp_directory_path();
    const auto tmp_cfg  = (tmp_dir / "vrc_rtt_selftest_providers.ini").string();
    const auto tmp_env  = (tmp_dir / "vrc_rtt_selftest_providers.env").string();

    core::Settings s_save;
    s_save.primary_provider  = core::TranslatorProvider::dashscope_qwen_mt;
    s_save.fallback_provider = core::FallbackProvider::google_free;
    s_save.live_compact_mode = true;
    s_save.voice_typing_mode = true;
    s_save.hud_font_delta    = 1;
    s_save.language_presets  = "ru:ja,en:zh";
    s_save.peer_vad_threshold        = 0.52f;
    s_save.echo_guard_enabled        = false;
    s_save.echo_guard_boost          = 0.35f;
    s_save.peer_auto_detect_lang     = true;
    s_save.translation_cache_enabled = false;
    s_save.osc_auto_clear_sec        = 25;
    CHECK(s_save.save(tmp_cfg));

    core::Settings s_load;
    CHECK(s_load.load(tmp_cfg));
    CHECK(s_load.primary_provider == core::TranslatorProvider::dashscope_qwen_mt);
    CHECK(s_load.fallback_provider == core::FallbackProvider::google_free);
    CHECK(s_load.live_compact_mode == true);
    CHECK(s_load.voice_typing_mode == true);
    CHECK(s_load.hud_font_delta == 1);
    CHECK(s_load.language_presets == "ru:ja,en:zh");
    CHECK(std::abs(s_load.peer_vad_threshold - 0.52f) < 0.01f);
    CHECK(s_load.echo_guard_enabled == false);
    CHECK(std::abs(s_load.echo_guard_boost - 0.35f) < 0.01f);
    CHECK(s_load.peer_auto_detect_lang == true);
    CHECK(s_load.translation_cache_enabled == false);
    CHECK(s_load.osc_auto_clear_sec == 25);

    core::EnvConfig e_save;
    e_save.dashscope_api_key    = "sk-test-dashscope-1234";
    e_save.dashscope_region     = "cn";
    e_save.dashscope_mt_model   = "qwen-mt-plus";
    e_save.dashscope_chat_model = "qwen-plus";
    e_save.opencode_api_key     = "sk-test-oc-5678";
    CHECK(core::save_env_keys(tmp_env, e_save));

    const core::EnvConfig e_load = core::load_env(tmp_env);
    CHECK(e_load.dashscope_api_key == "sk-test-dashscope-1234");
    CHECK(e_load.dashscope_region == "cn");
    CHECK(e_load.dashscope_mt_model == "qwen-mt-plus");
    CHECK(e_load.dashscope_chat_model == "qwen-plus");
    CHECK(e_load.opencode_api_key == "sk-test-oc-5678");

    std::error_code ec;
    std::filesystem::remove(tmp_cfg, ec);
    std::filesystem::remove(tmp_env, ec);

    // 5. Expanded S2T & Local GGUF model catalog integrity
    {
        core::ModelManager mm;
        std::size_t        s2t_cnt = 0;
        std::size_t        llm_cnt = 0;
        std::vector<std::string> seen_ids;
        for (const auto& e : mm.catalog()) {
            CHECK(!e.id.empty() && !e.name.empty() && !e.filename.empty());
            CHECK(e.url.starts_with("https://") || e.url.starts_with("github://"));
            CHECK(e.expected_bytes > 0);
            for (const auto& prev : seen_ids) { CHECK(prev != e.id); }
            seen_ids.push_back(e.id);
            if (e.kind == core::ModelKind::whisper_asr) { ++s2t_cnt; }
            if (e.kind == core::ModelKind::local_llm_gguf) { ++llm_cnt; }
        }
        CHECK(s2t_cnt >= 10);
        CHECK(llm_cnt >= 7);
        CHECK(mm.find("qwen3.5-4b-q4") != nullptr);
        CHECK(mm.find("gemma-4-e4b-it-q4") != nullptr);
        CHECK(mm.find("hymt3-7b-q4") != nullptr);
        CHECK(mm.find("dpdfnet-baseline") != nullptr);
        CHECK(mm.find("ced-mini-tagger") != nullptr);
    }
}

void test_cache_echo_guard_and_models_list()
{
    using namespace vrctt;

    // 1. ShortPhraseCache: put/lookup, hit counting, LRU eviction, clear
    {
        translate::ShortPhraseCache cache;
        translate::ShortPhraseCache::Entry out{};
        CHECK(!cache.lookup("k1", out));
        CHECK(cache.size() == 0 && cache.hits() == 0);

        const auto now = std::chrono::steady_clock::now();
        cache.put("k1", {"ありがとう", "arigatou · спасибо", "OpenCode", now});
        CHECK(cache.size() == 1);
        CHECK(cache.lookup("k1", out));
        CHECK(out.translation == "ありがとう");
        CHECK(out.reading_or_check == "arigatou · спасибо");
        CHECK(cache.hits() == 1);

        // Overwrite existing key does not grow size
        cache.put("k1", {"ありがとうございます", "", "OpenCode", now});
        CHECK(cache.size() == 1);
        CHECK(cache.lookup("k1", out));
        CHECK(out.translation == "ありがとうございます");

        // Eviction past k_max_entries
        for (std::size_t i = 0; i < translate::ShortPhraseCache::k_max_entries + 10; ++i) {
            cache.put("phrase_" + std::to_string(i), {"t_" + std::to_string(i), "", "OpenCode", now});
        }
        CHECK(cache.size() == translate::ShortPhraseCache::k_max_entries);
        CHECK(!cache.lookup("k1", out));
        CHECK(cache.lookup("phrase_" + std::to_string(translate::ShortPhraseCache::k_max_entries + 9), out));

        cache.clear();
        CHECK(cache.size() == 0);
    }

    // 2. OpenAI /models list parser (dedup + sorted + resilient to malformed JSON)
    {
        const std::string body =
            R"({"object":"list","data":[{"id":"minimax-m2.5"},{"id":"deepseek-v4.1-flash"},{"id":"minimax-m2.5"},{"id":"glm-5.3-flash"}]})";
        const auto list = translate::parse_openai_models_list(body);
        CHECK(list.size() == 3);
        if (list.size() == 3) {
            CHECK(list[0] == "deepseek-v4.1-flash");
            CHECK(list[1] == "glm-5.3-flash");
            CHECK(list[2] == "minimax-m2.5");
        }
        CHECK(translate::parse_openai_models_list("not json").empty());
        CHECK(translate::parse_openai_models_list(R"({"data":[]})").empty());
    }

    // 3. Echo Guard with barge-in
    {
        float p1[] = {0.60f, 0.20f, 0.90f};
        pipeline::apply_echo_guard(p1, false, 0.03f, 0.10f, 0.25f);
        CHECK(std::abs(p1[0] - 0.60f) < 1e-4f);

        // Peer active and mic quieter -> dampened by boost, clamped >= 0
        pipeline::apply_echo_guard(p1, true, 0.04f, 0.10f, 0.25f);
        CHECK(std::abs(p1[0] - 0.35f) < 1e-4f);
        CHECK(std::abs(p1[1] - 0.00f) < 1e-4f);
        CHECK(std::abs(p1[2] - 0.65f) < 1e-4f);

        // Barge-in: user speaks clearly louder than peer -> untouched!
        float p2[] = {0.75f, 0.50f};
        pipeline::apply_echo_guard(p2, true, 0.16f, 0.10f, 0.25f);
        CHECK(std::abs(p2[0] - 0.75f) < 1e-4f);
        CHECK(std::abs(p2[1] - 0.50f) < 1e-4f);
    }

    // 4. Qwen3-ASR detected language extraction + incoming source_lang_override in prompts
    {
        std::string txt, err, det;
        const std::string qjson =
            R"({"choices":[{"message":{"content":"language Japanese<asr_text>こんにちは"}}]})";
        CHECK(asr::parse_qwen_chat_completion(qjson, txt, err, nullptr, &det));
        CHECK(txt == "こんにちは");
        CHECK(det == "ja");

        std::string txt2, err2, det2;
        const std::string qjson2 =
            R"({"choices":[{"message":{"content":"language Korean<asr_text>안녕하세요"}}]})";
        CHECK(asr::parse_qwen_chat_completion(qjson2, txt2, err2, nullptr, &det2));
        CHECK(txt2 == "안녕하세요");
        CHECK(det2 == "ko");

        // Incoming translation with source_lang_override = "ko" when pair is RU <-> JA
        core::Settings s;
        s.my_language     = "ru";
        s.target_language = "ja";
        core::Glossary g;
        translate::TranslationRequest req{core::UtteranceDirection::incoming, "안녕하세요", {}, "ko"};
        const auto msgs = translate::build_chat_messages(req, s, g, false);
        const std::string sys{(*msgs.as_array())[0].find("content")->as_string()};
        CHECK(sys.find("Korean") != std::string::npos);
        CHECK(sys.find("Russian") != std::string::npos);

        const auto qmt = translate::build_qwen_mt_payload("qwen-mt-flash", req, s, g);
        const auto* opts = qmt.find("translation_options");
        CHECK(opts != nullptr && opts->find("source_lang")->as_string() == "Korean");
        CHECK(opts != nullptr && opts->find("target_lang")->as_string() == "Russian");
    }
}

void test_noise_oscquery_tts_and_profiles()
{
    using namespace vrctt;

    // 1. Audio Noise Suppressor: 85 Hz HPF attenuates 40 Hz rumble while preserving 1000 Hz tone;
    //    Wiener denoiser suppresses steady broadband noise cleanly with finite outputs.
    {
        audio::NoiseSuppressor ns;
        ns.set_level(audio::NoiseSuppressionLevel::hpf_only);

        constexpr int N = 4096;
        std::vector<float> low_40hz(N), mid_1khz(N), out_low, out_mid;
        for (int i = 0; i < N; ++i) {
            const float t = static_cast<float>(i) / 16000.0f;
            low_40hz[static_cast<std::size_t>(i)] = 0.5f * std::sin(2.0f * 3.14159265f * 40.0f * t);
            mid_1khz[static_cast<std::size_t>(i)] = 0.5f * std::sin(2.0f * 3.14159265f * 1000.0f * t);
        }
        ns.process(low_40hz, out_low);
        ns.reset();
        ns.process(mid_1khz, out_mid);
        CHECK(out_low.size() == low_40hz.size());
        CHECK(out_mid.size() == mid_1khz.size());

        const float in_low_rms  = audio::measure_levels(std::span<const float>{low_40hz}.subspan(1024)).rms;
        const float out_low_rms = audio::measure_levels(std::span<const float>{out_low}.subspan(1024)).rms;
        const float in_mid_rms  = audio::measure_levels(std::span<const float>{mid_1khz}.subspan(1024)).rms;
        const float out_mid_rms = audio::measure_levels(std::span<const float>{out_mid}.subspan(1024)).rms;
        CHECK(out_low_rms < in_low_rms * 0.30f);
        CHECK(out_mid_rms > in_mid_rms * 0.90f);

        // Spectral denoiser on steady pseudo-random noise
        ns.set_level(audio::NoiseSuppressionLevel::strong);
        std::vector<float> noise(8192);
        std::uint32_t rng = 0x12345678u;
        for (float& s : noise) {
            rng = rng * 1664525u + 1013904223u;
            s   = (static_cast<float>(rng >> 8) / static_cast<float>(1u << 24) - 0.5f) * 0.12f;
        }
        std::vector<float> out_noise;
        ns.process(noise, out_noise);
        CHECK(out_noise.size() >= 4096);
        bool all_finite = true;
        for (float s : out_noise) {
            if (!std::isfinite(s)) { all_finite = false; break; }
        }
        CHECK(all_finite);
        const float n_in_rms  = audio::measure_levels(std::span<const float>{noise}.subspan(2048)).rms;
        const float n_out_rms = audio::measure_levels(std::span<const float>{out_noise}.subspan(2048)).rms;
        CHECK(n_out_rms < n_in_rms * 0.50f);
    }

    // 2. OSCQuery JSON + mDNS service announcement & VRChat port parser
    {
        const std::string hi = osc::build_oscquery_host_info_json("VRC-RTT", "127.0.0.1", 51234);
        const auto hi_json = core::Json::parse(hi);
        CHECK(hi_json.has_value() && hi_json->is_object());
        if (hi_json) {
            CHECK(hi_json->find("NAME")->as_string() == "VRC-RTT");
            CHECK(hi_json->find("OSC_PORT")->as_int() == 51234);
            CHECK(hi_json->find("OSC_TRANSPORT")->as_string() == "UDP");
        }
        const std::string root = osc::build_oscquery_root_json();
        CHECK(root.find("/avatar/parameters/MuteSelf") != std::string::npos);

        const auto vrc_pkt = osc::build_mdns_service_announcement("VRChat-Client-987654", "_osc._udp.local.", 9123);
        CHECK(osc::parse_mdns_vrchat_osc_port(vrc_pkt) == 9123);

        const auto self_pkt = osc::build_mdns_service_announcement("VRC-RTT", "_osc._udp.local.", 51234);
        CHECK(osc::parse_mdns_vrchat_osc_port(self_pkt) == 0);

        const auto q_pkt = osc::build_mdns_ptr_query("_osc._udp.local.");
        CHECK(q_pkt.size() > 16);
        CHECK(osc::parse_mdns_vrchat_osc_port(q_pkt) == 0);
    }

    // 3. TTS helpers: WAV PCM parser, OpenAI /audio/speech payload, VOICEVOX URLs
    {
        // Build a minimal 4-sample 16 kHz mono 16-bit PCM WAV buffer
        std::vector<std::uint8_t> wav(44 + 8, 0);
        std::memcpy(wav.data(), "RIFF", 4);
        const std::uint32_t riff_sz = 36 + 8;
        std::memcpy(wav.data() + 4, &riff_sz, 4);
        std::memcpy(wav.data() + 8, "WAVE", 4);
        std::memcpy(wav.data() + 12, "fmt ", 4);
        const std::uint32_t fmt_sz = 16;
        const std::uint16_t pcm_fmt = 1, ch = 1, align = 2, bps = 16;
        const std::uint32_t sr = 24000, br = 48000;
        std::memcpy(wav.data() + 16, &fmt_sz, 4);
        std::memcpy(wav.data() + 20, &pcm_fmt, 2);
        std::memcpy(wav.data() + 22, &ch, 2);
        std::memcpy(wav.data() + 24, &sr, 4);
        std::memcpy(wav.data() + 28, &br, 4);
        std::memcpy(wav.data() + 32, &align, 2);
        std::memcpy(wav.data() + 34, &bps, 2);
        std::memcpy(wav.data() + 36, "data", 4);
        const std::uint32_t data_sz = 8;
        std::memcpy(wav.data() + 40, &data_sz, 4);
        const std::int16_t samples[4] = {1000, -1000, 2000, -2000};
        std::memcpy(wav.data() + 44, samples, 8);

        audio::WavPcm parsed{};
        CHECK(audio::parse_wav_pcm(wav, parsed));
        CHECK(parsed.channels == 1 && parsed.sample_rate == 24000 && parsed.samples.size() == 4);
        if (parsed.samples.size() == 4) { CHECK(parsed.samples[0] == 1000 && parsed.samples[3] == -2000); }
        const std::uint8_t bad[4] = {'N', 'O', 'P', 'E'};
        CHECK(!audio::parse_wav_pcm(bad, parsed));

        const std::string oa = audio::build_openai_tts_payload("kokoro", "jf_alpha", "こんにちは", 1.15f);
        const auto oa_j = core::Json::parse(oa);
        CHECK(oa_j.has_value() && oa_j->find("model")->as_string() == "kokoro");
        CHECK(oa_j.has_value() && oa_j->find("voice")->as_string() == "jf_alpha");
        CHECK(oa_j.has_value() && oa_j->find("response_format")->as_string() == "wav");

        const std::string gsv = audio::build_gptsovits_tts_payload(
            "Hello there", "en", "C:\\ref\\hutao.wav", "你好呀，今天也一起玩吧！", 1.05f);
        const auto gsv_j = core::Json::parse(gsv);
        CHECK(gsv_j.has_value() && gsv_j->find("text")->as_string() == "Hello there.");
        CHECK(gsv_j.has_value() && gsv_j->find("text_lang")->as_string() == "en");
        CHECK(gsv_j.has_value() && gsv_j->find("prompt_lang")->as_string() == "zh");
        CHECK(gsv_j.has_value() && gsv_j->find("ref_audio_path")->as_string() == "C:\\ref\\hutao.wav");
        CHECK(gsv_j.has_value() && gsv_j->find("media_type")->as_string() == "wav");
        CHECK(gsv_j.has_value() && gsv_j->find("top_k")->as_int() == 10);

        const std::string fish = audio::build_fish_speech_tts_payload("你好世界", "furina");
        const auto fish_j = core::Json::parse(fish);
        CHECK(fish_j.has_value() && fish_j->find("reference_id")->as_string() == "furina");
        CHECK(fish_j.has_value() && fish_j->find("format")->as_string() == "wav");
        const auto fish_auto = core::Json::parse(audio::build_fish_speech_tts_payload("你好", "auto"));
        CHECK(fish_auto.has_value() && fish_auto->find("reference_id") == nullptr);

        const std::string vvq = audio::build_voicevox_query_url("http://127.0.0.1:50021/", "こんにちは", "3");
        CHECK(vvq.starts_with("http://127.0.0.1:50021/audio_query?text="));
        CHECK(vvq.ends_with("&speaker=3"));
        CHECK(audio::build_voicevox_synth_url("http://127.0.0.1:50021/", "8") ==
              "http://127.0.0.1:50021/synthesis?speaker=8");
        CHECK(audio::build_voicevox_synth_url("http://127.0.0.1:50021/", "8", true) ==
              "http://127.0.0.1:50021/synthesis?speaker=8&enable_interrogative_upspeak=true");
        CHECK(audio::build_voicevox_synth_url("http://127.0.0.1:50021/", "8", false) ==
              "http://127.0.0.1:50021/synthesis?speaker=8&enable_interrogative_upspeak=false");

        // VOICEVOX text sanitization & AudioQuery expression tuning
        CHECK(audio::sanitize_voicevox_text("*やった*!!! ねえ... すごい~ \xF0\x9F\x98\x82") ==
              "やった! ねえ\xE2\x80\xA6 すごい\xEF\xBD\x9E");
        {
            audio::TtsConfig vv_cfg{};
            vv_cfg.speed                   = 1.05f;
            vv_cfg.voicevox_intonation     = 1.24f;
            vv_cfg.voicevox_pitch          = 0.02f;
            vv_cfg.voicevox_pause_scale    = 1.15f;
            vv_cfg.voicevox_tempo_dynamics = 1.20f;

            // Standard VOICEVOX query (no tempoDynamicsScale) must NOT inject unknown keys
            const std::string vv_raw =
                R"({"speedScale":1.0,"pitchScale":0.0,"intonationScale":1.0,"pauseLengthScale":1.0,"prePhonemeLength":0.1,"postPhonemeLength":0.1})";
            const auto vv_tuned = core::Json::parse(audio::apply_voicevox_query_tuning(vv_raw, vv_cfg));
            CHECK(vv_tuned.has_value());
            if (vv_tuned) {
                CHECK(std::abs(vv_tuned->find("intonationScale")->as_number() - 1.24) < 0.005);
                CHECK(std::abs(vv_tuned->find("pitchScale")->as_number() - 0.02) < 0.005);
                CHECK(std::abs(vv_tuned->find("pauseLengthScale")->as_number() - 1.15) < 0.005);
                CHECK(std::abs(vv_tuned->find("prePhonemeLength")->as_number() - 0.05) < 0.005);
                CHECK(vv_tuned->find("tempoDynamicsScale") == nullptr);
            }

            // AivisSpeech query (has tempoDynamicsScale) updates tempoDynamicsScale too
            const std::string aivis_raw =
                R"({"speedScale":1.0,"pitchScale":0.0,"intonationScale":1.0,"tempoDynamicsScale":1.0,"pauseLengthScale":1.0})";
            const auto aivis_tuned = core::Json::parse(audio::apply_voicevox_query_tuning(aivis_raw, vv_cfg));
            CHECK(aivis_tuned.has_value() && aivis_tuned->find("tempoDynamicsScale") != nullptr &&
                  std::abs(aivis_tuned->find("tempoDynamicsScale")->as_number() - 1.20) < 0.005);
        }

        // Sherpa Kokoro English OOV resolver (ensures "VRChat", "DeepSeek", "OpenAI", "RTX4090", compounds never get skipped)
        {
            std::unordered_set<std::string> lex{
                "a", "b", "c", "d", "e", "f", "g", "h", "i", "j", "k", "l", "m",
                "n", "o", "p", "q", "r", "s", "t", "u", "v", "w", "x", "y", "z",
                "chat", "deep", "seek", "open", "voice", "vox", "hello", "world",
                "discord", "full", "body", "live", "stream", "steam", "anime", "girl",
            };
            CHECK(audio::resolve_lexicon_oov_text("hello world Discord", lex) == "hello world Discord");
            CHECK(audio::resolve_lexicon_oov_text("我在玩VRChat和DeepSeek", lex) ==
                  "我在玩 v r chat 和 deep seek");
            CHECK(audio::resolve_lexicon_oov_text("OpenAI RTX4090 GPU", lex) ==
                  "open a i r t x 4090 g p u");
            CHECK(audio::resolve_lexicon_oov_text("SteamVR livestream AnimeGirl", lex) ==
                  "Steam v r live stream Anime Girl");
            // Models without English lexicon letters must stay untouched
            const std::unordered_set<std::string> zh_only_lex{};
            CHECK(audio::resolve_lexicon_oov_text("我在玩VRChat", zh_only_lex) == "我在玩VRChat");
        }

        // Windows voice matching: missing language returns empty (never falls back to unrelated default voice)
        const std::vector<audio::TtsVoiceInfo> win_voices{
            {"tok_en", "Microsoft David", "409", true},
            {"tok_ja", "Microsoft Ayumi", "411", true},
            {"tok_ru", "Microsoft Irina", "419", true},
        };
        CHECK(audio::windows_tts_has_language(win_voices, "ru"));
        CHECK(audio::windows_tts_has_language(win_voices, "ja"));
        CHECK(!audio::windows_tts_has_language(win_voices, "zh"));
        CHECK(audio::select_windows_tts_voice(win_voices, "", "zh").empty());
        CHECK(audio::select_windows_tts_voice(win_voices, "", "ja") == "tok_ja");
        CHECK(audio::select_windows_tts_voice(win_voices, "af_heart", "ru") == "tok_ru");
        CHECK(audio::select_windows_tts_voice(win_voices, "Microsoft David", "ja") == "tok_en");

        // Exact sub-locale preferred first, primary language fallback second (zh 804 vs zh-tw 404)
        const std::vector<audio::TtsVoiceInfo> zh_voices{
            {"tok_tw", "Microsoft Hanhan", "404", true},
            {"tok_cn", "Microsoft Huihui", "804", true},
        };
        CHECK(audio::windows_tts_has_language(zh_voices, "zh"));
        CHECK(audio::windows_tts_has_language(zh_voices, "zh-tw"));
        CHECK(audio::select_windows_tts_voice(zh_voices, "", "zh") == "tok_cn");
        CHECK(audio::select_windows_tts_voice(zh_voices, "", "zh-tw") == "tok_tw");
        const std::vector<audio::TtsVoiceInfo> hk_only{{"tok_hk", "Microsoft Tracy", "C04", true}};
        CHECK(audio::windows_tts_has_language(hk_only, "zh"));
        CHECK(audio::select_windows_tts_voice(hk_only, "", "zh") == "tok_hk");

        // Virtual Audio Cable detection & speaker ID / sidecar health URL helpers
        const std::vector<std::string> with_vbc{"Speakers (Realtek)", "CABLE Input (VB-Audio Virtual Cable)", "Headset"};
        CHECK(audio::detect_virtual_audio_cable(with_vbc) == "CABLE Input (VB-Audio Virtual Cable)");
        const std::vector<std::string> with_vac{"Speakers (Realtek)", "Line 1 (Virtual Audio Cable)"};
        CHECK(audio::detect_virtual_audio_cable(with_vac) == "Line 1 (Virtual Audio Cable)");
        const std::vector<std::string> no_cable{"System Default Audio Output", "Speakers (Realtek)"};
        CHECK(audio::detect_virtual_audio_cable(no_cable).empty());

        CHECK(audio::parse_speaker_id_or_default("0", 5) == 0);
        CHECK(audio::parse_speaker_id_or_default("12: zm_1 (ZH Male)", 0) == 12);
        CHECK(audio::parse_speaker_id_or_default("af_heart", 3) == 3);
        CHECK(audio::parse_speaker_id_or_default("", 2) == 2);

        CHECK(audio::build_tts_health_url("http://127.0.0.1:50021/", 2) == "http://127.0.0.1:50021/version");
        CHECK(audio::build_tts_health_url("http://127.0.0.1:8880/v1/audio/speech", 3) ==
              "http://127.0.0.1:8880/v1/models");
        CHECK(audio::build_tts_health_url("http://127.0.0.1:9880/tts", 3) == "http://127.0.0.1:9880/openapi.json");
        CHECK(audio::build_tts_health_url("http://127.0.0.1:8080/v1/tts", 3) == "http://127.0.0.1:8080/v1/health");
        CHECK(audio::build_tts_health_url("http://127.0.0.1:9090", 3) == "http://127.0.0.1:9090/health");
        CHECK(audio::infer_sidecar_working_dir("C:\\GPT-SoVITS\\runtime\\python.exe") == "C:\\GPT-SoVITS");
        CHECK(audio::infer_sidecar_working_dir("C:\\fish-speech\\.venv\\Scripts\\python.exe") == "C:\\fish-speech");
        CHECK(audio::infer_sidecar_working_dir("C:\\Aivis\\run.exe") == "C:\\Aivis");

        CHECK(audio::extract_url_origin("http://127.0.0.1:10101/version") == "http://127.0.0.1:10101");
        CHECK(audio::extract_url_origin("HTTP://LOCALHOST:50021/speakers") == "http://127.0.0.1:50021");
        CHECK(audio::extract_url_origin("not-a-url").empty());
        CHECK(audio::tts_sidecar_matches_endpoint("http://127.0.0.1:10101/version", "http://127.0.0.1:10101"));
        CHECK(audio::tts_sidecar_matches_endpoint("http://localhost:50021/version", "http://127.0.0.1:50021/"));
        CHECK(audio::tts_sidecar_matches_endpoint("http://127.0.0.1:8880/health", "http://127.0.0.1:8880/v1"));
        CHECK(!audio::tts_sidecar_matches_endpoint("http://127.0.0.1:10101/version", "http://127.0.0.1:50021"));
        CHECK(!audio::tts_sidecar_matches_endpoint("http://127.0.0.1:10101/version", "https://api.openai.com/v1"));
        CHECK(!audio::tts_sidecar_matches_endpoint("", "http://127.0.0.1:50021"));

        // Remote VOICEVOX/AivisSpeech & OpenAI/Kokoro voice list parsers
        {
            const auto vv_voices = audio::parse_voicevox_speakers_json(
                R"([{"name":"まお","styles":[{"name":"ノーマル","id":888753760},{"name":"ふつう","id":888753761}]},{"name":"ずんだもん","styles":[{"name":"ノーマル","id":3}]}])");
            CHECK(vv_voices.size() == 3);
            CHECK(vv_voices[0].id == "888753760" && vv_voices[0].label == "まお - ノーマル");
            CHECK(vv_voices[1].id == "888753761" && vv_voices[1].label == "まお - ふつう");
            CHECK(vv_voices[2].id == "3" && vv_voices[2].label == "ずんだもん - ノーマル");
            CHECK(audio::parse_voicevox_speakers_json("not json").empty());

            const auto oa_obj = audio::parse_openai_voices_json(R"({"voices":["af_heart","jf_alpha","zf_xiaobei"]})");
            CHECK(oa_obj.size() == 3 && oa_obj[1].id == "jf_alpha" && oa_obj[1].label == "jf_alpha");
            const auto oa_arr = audio::parse_openai_voices_json(R"(["nova","alloy"])");
            CHECK(oa_arr.size() == 2 && oa_arr[0].id == "nova");
        }

        // Sherpa-ONNX TTS model classification, Supertonic language normalization & voice labels
        CHECK(audio::classify_sherpa_tts_id("tts-supertonic-3-int8") == audio::SherpaTtsFamily::supertonic);
        CHECK(audio::classify_sherpa_tts_id("tts-kokoro-v1_1-zh-en") == audio::SherpaTtsFamily::kokoro);
        CHECK(audio::classify_sherpa_tts_id("tts-piper-zh-xiaoya") == audio::SherpaTtsFamily::vits);
        CHECK(audio::classify_sherpa_tts_id("tts-melo-zh-en") == audio::SherpaTtsFamily::vits);
        CHECK(audio::classify_sherpa_tts_id("tts-mms-th") == audio::SherpaTtsFamily::vits);
        CHECK(audio::classify_sherpa_tts_id("tts-pocket-en-int8") == audio::SherpaTtsFamily::pocket);
        CHECK(audio::classify_sherpa_tts_id("tts-zipvoice-zh-en-int8") == audio::SherpaTtsFamily::zipvoice);
        CHECK(audio::classify_sherpa_tts_id("unknown-id") == audio::SherpaTtsFamily::unknown);

        CHECK(audio::normalize_supertonic_lang("ru") == "ru");
        CHECK(audio::normalize_supertonic_lang("ja") == "ja");
        CHECK(audio::normalize_supertonic_lang("zh").empty());

        const auto st_labels = audio::build_sherpa_tts_voice_labels(audio::SherpaTtsFamily::supertonic, 10);
        CHECK(st_labels.size() == 10 && st_labels[0].starts_with("0: F1"));
        const auto kk_labels = audio::build_sherpa_tts_voice_labels(audio::SherpaTtsFamily::kokoro, 103);
        CHECK(kk_labels.size() == 103 && kk_labels[0].starts_with("0: af_maple") && kk_labels[3].starts_with("3: zf_1"));
        const auto kk10_labels = audio::build_sherpa_tts_voice_labels(audio::SherpaTtsFamily::kokoro, 53);
        CHECK(kk10_labels.size() == 53 && kk10_labels[3].starts_with("3: af_heart") && kk10_labels[37].starts_with("37: jf_alpha"));

        // Local TTS catalog resolution for ZH, RU, JA, EN, and zh-tw fallback
        {
            core::ModelManager tmm;
            const auto&        tcat      = tmm.catalog();
            auto               none_tts  = [](std::string_view) { return false; };
            CHECK(core::resolve_tts_model_for_language(tcat, "zh", "", none_tts) == "tts-piper-zh-xiaoya");
            CHECK(core::resolve_tts_model_for_language(tcat, "zh-tw", "", none_tts) == "tts-piper-zh-xiaoya");
            CHECK(core::resolve_tts_model_for_language(tcat, "ru", "", none_tts) == "tts-supertonic-3-int8");
            CHECK(core::resolve_tts_model_for_language(tcat, "ja", "", none_tts) == "tts-supertonic-3-int8");
            CHECK(core::resolve_tts_model_for_language(tcat, "th", "", none_tts) == "tts-mms-th");
            CHECK(tmm.find("tts-mms-th") != nullptr && tmm.find("tts-mms-th")->supports_language("th"));
            CHECK(tmm.find("tts-kokoro-v1_1-zh-en") != nullptr);
            CHECK(tmm.find("tts-piper-zh-chaowen") != nullptr);
            CHECK(tmm.find("tts-piper-zh-xiaoya")->filename.find("-fp16") == std::string::npos);
            CHECK(tmm.find("tts-piper-en-lessac") == nullptr); // espeak-ng removed in sherpa-onnx >= v2.0.0

            auto kokoro_fp32_only = [](std::string_view id) { return id == "tts-kokoro-v1_1-zh-en"; };
            CHECK(core::resolve_tts_model_for_language(tcat, "zh", "", kokoro_fp32_only) == "tts-kokoro-v1_1-zh-en");
            // Explicitly preferred model when runnable wins; when incompatible falls back to compatible runnable.
            CHECK(core::resolve_tts_model_for_language(tcat, "ru", "tts-kokoro-v1_1-zh-en", kokoro_fp32_only) ==
                  "tts-supertonic-3-int8");
        }
    }

    // 4. Per-Language-Pair Profiles + Phase 1-3 TTS settings round-trip
    {
        core::Settings s;
        s.tts_setup_mode                 = 1;
        s.my_language                    = "ru";
        s.target_language                = "ja";
        s.tone                           = core::TonePreset::polite;
        s.chatbox_format                 = core::ChatboxFormat::bilingual;
        s.show_back_check                = true;
        s.active_whisper_id              = "whisper-turbo-ru-q8_0";
        s.active_peer_asr_id             = "kotoba-whisper-v2.0-q5_0";
        s.tts_voice                      = "3";
        s.tts_provider                   = 4;
        s.tts_sherpa_model_id            = "tts-supertonic-3-int8";
        s.save_current_pair_profile();

        s.my_language                    = "ru";
        s.target_language                = "zh";
        s.tone                           = core::TonePreset::casual;
        s.chatbox_format                 = core::ChatboxFormat::target_only;
        s.show_back_check                = false;
        s.active_whisper_id              = "whisper-large-v3-turbo-q8_0";
        s.active_peer_asr_id.clear();
        s.tts_voice                      = "12";
        s.tts_provider                   = 4;
        s.tts_sherpa_model_id            = "tts-kokoro-v1_1-zh-en";
        s.save_current_pair_profile();

        s.mic_noise_suppression          = 3;
        s.peer_noise_suppression         = 1;
        s.osc_query_enabled              = false;
        s.tts_provider                   = 3;
        s.tts_direction                  = 2;
        s.tts_volume                     = 0.65f;
        s.tts_speed                      = 1.25f;
        s.tts_sherpa_threads             = 4;
        s.tts_sherpa_steps               = 8;
        s.tts_sherpa_silence_scale       = 0.35f;
        s.tts_ref_audio_path             = "C:\\refs\\sample.wav";
        s.tts_ref_text                   = "hello test";
        s.tts_wait_for_peer_silence      = false;
        s.tts_mic_passthrough            = true;
        s.tts_passthrough_hotkey_enabled = true;
        s.tts_passthrough_chord          = strata::key_chord{strata::key::f8, true, false, false};
        s.tts_sidecar_enabled            = true;
        s.tts_sidecar_exe                = "C:\\tts\\server.exe";
        s.tts_sidecar_args               = "--port 8880";
        s.tts_sidecar_health_url         = "http://127.0.0.1:8880/health";
        s.tts_sidecar_idle_unload_min    = 7;

        const auto tmp_cfg = (std::filesystem::temp_directory_path() / "vrc_rtt_selftest_v2.ini").string();
        CHECK(s.save(tmp_cfg));

        core::Settings loaded;
        CHECK(loaded.load(tmp_cfg));
        std::error_code ec;
        std::filesystem::remove(tmp_cfg, ec);

        CHECK(loaded.mic_noise_suppression == 3);
        CHECK(loaded.peer_noise_suppression == 1);
        CHECK(loaded.osc_query_enabled == false);
        CHECK(loaded.tts_setup_mode == 1);
        CHECK(loaded.tts_provider == 3);
        CHECK(loaded.tts_direction == 2);
        CHECK(std::abs(loaded.tts_volume - 0.65f) < 0.01f);
        CHECK(std::abs(loaded.tts_speed - 1.25f) < 0.01f);
        CHECK(loaded.tts_sherpa_threads == 4);
        CHECK(loaded.tts_sherpa_steps == 8);
        CHECK(std::abs(loaded.tts_sherpa_silence_scale - 0.35f) < 0.01f);
        CHECK(loaded.tts_ref_audio_path == "C:\\refs\\sample.wav");
        CHECK(loaded.tts_ref_text == "hello test");
        CHECK(loaded.tts_wait_for_peer_silence == false);
        CHECK(loaded.tts_mic_passthrough == true);
        CHECK(loaded.tts_passthrough_hotkey_enabled == true);
        CHECK(loaded.tts_passthrough_chord.key == strata::key::f8 && loaded.tts_passthrough_chord.ctrl);
        CHECK(loaded.tts_sidecar_enabled == true);
        CHECK(loaded.tts_sidecar_exe == "C:\\tts\\server.exe");
        CHECK(loaded.tts_sidecar_args == "--port 8880");
        CHECK(loaded.tts_sidecar_health_url == "http://127.0.0.1:8880/health");
        CHECK(loaded.tts_sidecar_idle_unload_min == 7);
        CHECK(loaded.pair_profiles.size() == 2);

        CHECK(loaded.apply_pair_profile("ru", "ja"));
        CHECK(loaded.tone == core::TonePreset::polite);
        CHECK(loaded.chatbox_format == core::ChatboxFormat::bilingual);
        CHECK(loaded.show_back_check == true);
        CHECK(loaded.active_peer_asr_id == "kotoba-whisper-v2.0-q5_0");
        CHECK(loaded.tts_voice == "3");
        CHECK(loaded.tts_provider == 4);
        CHECK(loaded.tts_sherpa_model_id == "tts-supertonic-3-int8");

        CHECK(loaded.apply_pair_profile("ru", "zh"));
        CHECK(loaded.tone == core::TonePreset::casual);
        CHECK(loaded.chatbox_format == core::ChatboxFormat::target_only);
        CHECK(loaded.show_back_check == false);
        CHECK(loaded.active_peer_asr_id.empty());
        CHECK(loaded.tts_voice == "12");
        CHECK(loaded.tts_provider == 4);
        CHECK(loaded.tts_sherpa_model_id == "tts-kokoro-v1_1-zh-en");

        // Deleting a model scrubs stale references from all saved pair profiles (ASR + TTS)
        loaded.scrub_deleted_asr_model("kotoba-whisper-v2.0-q5_0");
        loaded.scrub_deleted_tts_model("tts-kokoro-v1_1-zh-en");
        CHECK(loaded.apply_pair_profile("ru", "ja"));
        CHECK(loaded.active_peer_asr_id.empty());
        CHECK(loaded.tts_sherpa_model_id == "tts-supertonic-3-int8");
        CHECK(loaded.apply_pair_profile("ru", "zh"));
        CHECK(loaded.tts_sherpa_model_id.empty());

        // Legacy 7-field pair_profiles line backwards-compatibility check
        const auto legacy_cfg = (std::filesystem::temp_directory_path() / "vrc_rtt_legacy_pair.ini").string();
        {
            std::ofstream lf(legacy_cfg, std::ios::binary | std::ios::trunc);
            lf << "[pair_profiles]\n";
            lf << "count=1\n";
            lf << "p0=ru:en|1|0|1|whisper-large-v3-turbo-q8_0||af_heart\n";
        }
        core::Settings leg;
        leg.tts_setup_mode = 1;
        leg.tts_provider   = 2;
        CHECK(leg.load(legacy_cfg));
        std::filesystem::remove(legacy_cfg, ec);
        CHECK(leg.pair_profiles.size() == 1);
        if (leg.pair_profiles.size() == 1) {
            CHECK(leg.pair_profiles[0].tts_voice == "af_heart");
            CHECK(leg.pair_profiles[0].tts_provider == -1);
            CHECK(leg.pair_profiles[0].tts_model_id.empty());
        }
    }

    // 5. Installed-aware S2T model resolution (prevents stale/deleted pair_profiles from unloading Mic S2T)
    {
        core::ModelManager mm;
        const auto&        cat = mm.catalog();

        // Exact user regression: ru:ja profile points to deleted `whisper-large-v3-ru-q5_0`,
        // while `parakeet-tdt-0.6b-v3-q8` and `qwen3-asr-1.7b-q8` are installed.
        auto installed_a = [](std::string_view id) {
            return id == "parakeet-tdt-0.6b-v3-q8" || id == "qwen3-asr-1.7b-q8" || id == "qwen3-asr-0.6b-q8";
        };
        CHECK(core::resolve_asr_model_for_language(cat, "ru", "whisper-large-v3-ru-q5_0",
                                                   "parakeet-tdt-0.6b-v3-q8", installed_a) ==
              "parakeet-tdt-0.6b-v3-q8");
        CHECK(core::resolve_asr_model_for_language(cat, "ja", "qwen3-asr-0.6b-q8",
                                                   "qwen3-asr-1.7b-q8", installed_a) ==
              "qwen3-asr-0.6b-q8");

        // Incompatible model (kotoba JA-only) switching to ZH/TW when recommended qwen3-0.6b is NOT installed,
        // but whisper-large-v3-turbo-q8_0 IS installed -> picks installed compatible model instead of breaking S2T.
        auto installed_b = [](std::string_view id) {
            return id == "kotoba-whisper-v2.0-q5_0" || id == "whisper-large-v3-turbo-q8_0";
        };
        CHECK(core::resolve_asr_model_for_language(cat, "zh", "kotoba-whisper-v2.0-q5_0", "", installed_b) ==
              "whisper-large-v3-turbo-q8_0");
        CHECK(core::resolve_asr_model_for_language(cat, "zh-tw", "parakeet-tdt-0.6b-v3-q8", "", installed_b) ==
              "whisper-large-v3-turbo-q8_0");

        // Nothing installed yet -> falls back to compatible preferred or language recommendation.
        auto none_installed = [](std::string_view) { return false; };
        CHECK(core::resolve_asr_model_for_language(cat, "ja", "parakeet-tdt-0.6b-v3-q8", "", none_installed) ==
              "whisper-large-v3-turbo-q8_0");
        CHECK(core::resolve_asr_model_for_language(cat, "ru", "whisper-large-v3-ru-q5_0", "", none_installed) ==
              "parakeet-tdt-0.6b-v3-q8");
        CHECK(core::resolve_asr_model_for_language(cat, "ru", "sherpa-gigaam-v4-ru-en", "", none_installed) ==
              "sherpa-gigaam-v4-ru-en");
    }
}

void test_perf_optimizations_and_human_speech()
{
    using namespace vrctt;

    // 1. Dynamic Whisper audio_ctx bucketing (3-6x encoder speedup on typical 1-6s VRChat speech)
    CHECK(asr::compute_dynamic_audio_ctx(24000, 1500) == 256);   // 1.5s -> 256
    CHECK(asr::compute_dynamic_audio_ctx(80000, 1500) == 384);   // 5.0s -> 384
    CHECK(asr::compute_dynamic_audio_ctx(120000, 1500) == 512);  // 7.5s -> 512
    CHECK(asr::compute_dynamic_audio_ctx(400000, 1500) == 0);    // 25s  -> full default (1500)
    CHECK(asr::compute_dynamic_audio_ctx(24000, 200) == 0);      // never exceeds model max_ctx

    // 2. VRChat-safe Core 0 affinity mask
    CHECK(core::compute_vrc_safe_affinity_mask(4) == 0);
    CHECK(core::compute_vrc_safe_affinity_mask(8) == 0xFCu);
    CHECK(core::compute_vrc_safe_affinity_mask(16) == 0xFFFCu);

    // 3. llama-server optimized args & zero-regression safe fallback args
    {
        translate::LlamaLaunchOptions opts{};
        opts.port               = 18791;
        opts.use_gpu            = true;
        opts.gpu_layers         = 99;
        opts.gpu_device         = 1;
        opts.cpu_threads        = 4;
        opts.context_size       = 1024;
        opts.low_priority       = true;
        opts.low_lag_microbatch = true;

        const std::string opt_args = translate::build_llama_server_args("hymt.gguf", opts, false);
        CHECK(opt_args.find("-fa on") != std::string::npos);
        CHECK(opt_args.find("-np 2 --kv-unified -sps 0.5 --cache-ram 64") != std::string::npos);
        CHECK(opt_args.find("--cache-reuse 32") != std::string::npos);
        CHECK(opt_args.find("--poll 0") != std::string::npos);
        CHECK(opt_args.find("-b 256 -ub 128") != std::string::npos);
        CHECK(opt_args.find("-ctk q8_0") == std::string::npos);
        CHECK(opt_args.find("--reasoning-budget 0 --reasoning-format none --jinja") != std::string::npos);
        CHECK(opt_args.find("--main-gpu 1") != std::string::npos);

        // Max Speed (`low_lag_microbatch=false`) MUST still keep Flash Attention `-fa on` with larger microbatches!
        opts.low_lag_microbatch = false;
        const std::string max_args = translate::build_llama_server_args("hymt.gguf", opts, false);
        CHECK(max_args.find("-fa on") != std::string::npos);
        CHECK(max_args.find("-b 512 -ub 256") != std::string::npos);
        CHECK(max_args.find("-ctk q8_0") == std::string::npos);

        const std::string safe_args = translate::build_llama_server_args("hymt.gguf", opts, true);
        CHECK(safe_args.find("--poll 0") == std::string::npos);
        CHECK(safe_args.find("-fa on") == std::string::npos);
        CHECK(safe_args.find("--main-gpu") == std::string::npos);
        CHECK(safe_args.find("-ngl 99") != std::string::npos);
    }

    // 4. Human speech: small mid-sentence pauses stay intact; nonstop speakers split cleanly on brief breaths
    {
        asr::VadSegmenter seg;
        std::vector<std::vector<float>> completed;
        asr::VadParams vp{};
        vp.threshold       = 0.5f;
        vp.min_speech_ms   = 96;
        vp.min_silence_ms  = 450;  // ~15 windows -> brief 160ms thinking pause does NOT chop early speech!
        vp.soft_split_ms   = 1200; // After 1.2s of nonstop talk, next 160ms breath splits cleanly
        vp.soft_silence_ms = 160;  // 5 windows
        vp.max_speech_ms   = 5000;
        vp.pre_roll_ms     = 128;
        vp.emit_partials   = false;

        seg.configure(vp, {
            .evaluate_probs = [](std::span<const float> s, std::vector<float>& probs) {
                const std::size_t nw = s.size() / 512;
                probs.resize(nw);
                for (std::size_t i = 0; i < nw; ++i) {
                    const auto w = audio::measure_levels(s.subspan(i * 512, 512));
                    probs[i]     = w.rms > 0.05f ? 0.95f : 0.02f;
                }
            },
            .reset_vad_state       = [] {},
            .on_speech_start       = nullptr,
            .on_partial_audio      = nullptr,
            .on_utterance_complete = [&](std::vector<float> u) { completed.push_back(std::move(u)); },
        });

        std::vector<float> speech_short(512 * 16, 0.15f); // ~512 ms
        std::vector<float> brief_pause(512 * 6, 0.0f);    // ~192 ms (shorter than 450ms, longer than 160ms!)
        std::vector<float> speech_long(512 * 30, 0.15f);  // ~960 ms (cumulative > 1.2s)

        // Short speech + 192ms thinking pause + more speech -> stays ONE sentence until soft_split_ms!
        seg.push_samples(speech_short);
        seg.push_samples(brief_pause);
        CHECK(completed.empty()); // Did NOT split on brief early thinking pause!

        // Continue speaking past soft_split_ms, then take a brief 192ms breath -> cleanly splits!
        seg.push_samples(speech_long);
        seg.push_samples(brief_pause);
        CHECK(completed.size() == 1);
    }

    // 5. Human stuttering inside a real sentence collapses cleanly without dropping the message,
    //    while pure standalone Whisper hallucination loops remain strictly rejected.
    {
        const auto h1 = asr::filter_asr_output("wait wait wait wait, hold on!", 0.1f, {}, -0.15f);
        CHECK(h1.keep);
        CHECK(h1.cleaned_text == "wait wait, hold on!");

        const auto h2 = asr::filter_asr_output("нет нет нет нет нет, не иди туда", 0.1f, {}, -0.15f);
        CHECK(h2.keep);
        CHECK(h2.cleaned_text == "нет нет, не иди туда");

        const auto bad1 = asr::filter_asr_output("ああああああああああ", 0.1f, {}, -0.15f);
        CHECK(!bad1.keep);

        const auto bad2 = asr::filter_asr_output(
            "ありがとうありがとうありがとうありがとうありがとうありがとうありがとう", 0.1f, {}, -0.15f);
        CHECK(!bad2.keep);

        // Whisper 2x/3x short-utterance echoes collapse cleanly to a single phrase
        const auto e1 = asr::filter_asr_output("Ну да. Ну да.", 0.1f, {}, -0.25f);
        CHECK(e1.keep && e1.cleaned_text == "Ну да.");
        const auto e2 = asr::filter_asr_output("Привет! Привет!", 0.1f, {}, -0.25f);
        CHECK(e2.keep && e2.cleaned_text == "Привет!");
        const auto e3 = asr::filter_asr_output("Какой ты язык, брат? Какой ты язык, брат?", 0.1f, {}, -0.25f);
        CHECK(e3.keep && e3.cleaned_text == "Какой ты язык, брат?");
        const auto e4 = asr::filter_asr_output("Что-то ноль это такое Что-то ноль это такое", 0.1f, {}, -0.25f);
        CHECK(e4.keep && e4.cleaned_text == "Что-то ноль это такое");
        const auto e5 = asr::filter_asr_output("надопры надопры", 0.1f, {}, -0.25f);
        CHECK(e5.keep && e5.cleaned_text == "надопры");
        const auto e6 = asr::filter_asr_output("好厉害！好厉害！", 0.1f, {}, -0.25f);
        CHECK(e6.keep && e6.cleaned_text == "好厉害！");
        const auto e7 = asr::filter_asr_output("何だっけ?何だっけ?", 0.1f, {}, -0.25f);
        CHECK(e7.keep && e7.cleaned_text == "何だっけ?");
        // Intentional short double-words stay intact
        const auto keep_dup1 = asr::filter_asr_output("Да, да.", 0.1f, {}, -0.25f);
        CHECK(keep_dup1.keep && keep_dup1.cleaned_text == "Да, да.");
        const auto keep_dup2 = asr::filter_asr_output("ладно ладно", 0.1f, {}, -0.25f);
        CHECK(keep_dup2.keep && keep_dup2.cleaned_text == "ладно ладно");

        // Common short replies ("Да", "Во!", "拜拜") survive moderate logprob while random breath fragments stay dropped
        CHECK(asr::filter_asr_output("Да", 0.15f, {}, -0.90f).keep);
        CHECK(asr::filter_asr_output("Да.", 0.15f, {}, -0.95f).keep);
        CHECK(asr::filter_asr_output("Во!", 0.15f, {}, -0.85f).keep);
        CHECK(asr::filter_asr_output("拜拜", 0.15f, {}, -0.90f).keep);
        CHECK(!asr::filter_asr_output("сэ", 0.15f, {}, -0.85f).keep);
        CHECK(!asr::filter_asr_output("Да", 0.75f, {}, -0.90f).keep);

        // Short-prefix stutters & standalone repeated affirmations collapse instead of being dropped
        const auto r1 = asr::filter_asr_output("Сум, да-да-да-да-да", 0.15f, {}, -0.35f);
        CHECK(r1.keep && r1.cleaned_text == "Сум, да-да");
        const auto r2 = asr::filter_asr_output("да-да-да-да-да", 0.15f, {}, -0.30f);
        CHECK(r2.keep && r2.cleaned_text == "да-да");
        const auto r3 = asr::filter_asr_output("да да да да", 0.15f, {}, -0.30f);
        CHECK(r3.keep && r3.cleaned_text == "да да");
        const auto r4 = asr::filter_asr_output("对对对对", 0.15f, {}, -0.30f);
        CHECK(r4.keep && r4.cleaned_text == "对对");
        const auto r5 = asr::filter_asr_output("你好你好你好你好", 0.15f, {}, -0.30f);
        CHECK(r5.keep && r5.cleaned_text == "你好你好");
        // Runaway 7x loops still rejected
        CHECK(!asr::filter_asr_output("да-да-да-да-да-да-да", 0.15f, {}, -0.30f).keep);

        // Fast mute-flush captures crisp ~96ms speech burst sitting in pending_
        {
            asr::VadSegmenter               mseg;
            std::vector<std::vector<float>> flushed;
            asr::VadParams                  mvp{};
            mvp.threshold     = 0.5f;
            mvp.min_speech_ms = 180;
            mvp.emit_partials = false;
            mseg.configure(mvp, {
                .evaluate_probs = [](std::span<const float> s, std::vector<float>& probs) {
                    const std::size_t nw = s.size() / 512;
                    probs.resize(nw);
                    for (std::size_t i = 0; i < nw; ++i) {
                        probs[i] = audio::measure_levels(s.subspan(i * 512, 512)).rms > 0.05f ? 0.95f : 0.02f;
                    }
                },
                .reset_vad_state       = [] {},
                .on_speech_start       = nullptr,
                .on_partial_audio      = nullptr,
                .on_utterance_complete = [&](std::vector<float> u) { flushed.push_back(std::move(u)); },
            });
            // Push 900 samples (~56 ms - less than 2 full windows, so still buffered in pending_!) + 600 more
            std::vector<float> burst1(900, 0.15f);
            mseg.push_samples(burst1);
            CHECK(mseg.has_buffered_audio());
            CHECK(!mseg.is_speaking());
            mseg.flush(); // Pads partial window to 2x512 -> triggers speech -> finalizes!
            CHECK(flushed.size() == 1);
            CHECK(!mseg.has_buffered_audio());
        }
    }

    // 6. Performance profile preset + Settings persistence round-trip
    {
        core::Settings s;
        s.apply_performance_profile(1, 12); // VRChat Low-Lag
        CHECK(s.perf_profile == 1);
        CHECK(s.whisper_dynamic_ctx == true);
        CHECK(s.tts_sherpa_threads == 2);
        CHECK(s.live_partial_preview == false);
        CHECK(s.pause_partials_in_vrchat == true);
        CHECK(s.low_priority_ai == true);
        CHECK(s.reserve_vrchat_cores == true);
        CHECK(s.local_llm_idle_unload_min == 3);
        s.whisper_gpu_device   = 1;
        s.local_llm_gpu_device = 0;

        const auto tmp = (std::filesystem::temp_directory_path() / "vrc_rtt_selftest_perf.ini").string();
        CHECK(s.save(tmp));
        core::Settings l;
        CHECK(l.load(tmp));
        std::error_code ec;
        std::filesystem::remove(tmp, ec);

        CHECK(l.perf_profile == 1);
        CHECK(l.whisper_dynamic_ctx == true);
        CHECK(l.tts_sherpa_threads == 2);
        CHECK(l.whisper_beam_size == 1);
        CHECK(l.whisper_gpu_device == 1);
        CHECK(l.local_llm_gpu_device == 0);
        CHECK(l.low_priority_ai == true);
        CHECK(l.reserve_vrchat_cores == true);
        CHECK(l.pause_partials_in_vrchat == true);
        CHECK(l.local_llm_idle_unload_min == 3);
    }

    // 7. S2T accuracy upgrades: AGC lifts quiet speech even after a loud pop without boosting silence;
    //    rolling ASR prompt appends recent context cleanly and respects UTF-8 char limits.
    {
        // 0.2s loud pop (0.95 peak), 0.3s silent dropout, 0.5s quiet fading speech (0.025 peak)
        std::vector<float> clip(16000, 0.0f);
        for (std::size_t i = 0; i < 3200; ++i) {
            clip[i] = 0.95f * std::sin(2.0f * 3.14159265f * 400.0f * static_cast<float>(i) / 16000.0f);
        }
        // [3200..8000): pure silent packet-loss dropout (0.0f)
        for (std::size_t i = 8000; i < 16000; ++i) {
            clip[i] = 0.025f * std::sin(2.0f * 3.14159265f * 500.0f * static_cast<float>(i) / 16000.0f);
        }
        audio::normalize_utterance(clip, 0.11f, 6.0f);
        const auto pop_lv   = audio::measure_levels(std::span<const float>{clip}.subspan(0, 3200));
        const auto gap_lv   = audio::measure_levels(std::span<const float>{clip}.subspan(3200, 4800));
        const auto quiet_lv = audio::measure_levels(std::span<const float>{clip}.subspan(9600, 6400));
        CHECK(pop_lv.peak <= 0.98f);
        CHECK(gap_lv.rms < 1e-5f);
        CHECK(quiet_lv.rms > 0.07f); // Old peak-clamped normalizer left this at ~0.017; AGC lifts it cleanly!

        // Rolling ASR prompt
        const std::string p1 = pipeline::build_rolling_asr_prompt("VRChat:", "Мы идём в новый мир", 120);
        CHECK(p1 == "VRChat: Мы идём в новый мир");
        const std::string long_recent(200, 'a');
        const std::string p2 = pipeline::build_rolling_asr_prompt("Hint:", "hello world " + long_recent, 40);
        CHECK(p2.starts_with("Hint: "));
        CHECK(core::text::utf8_char_count(p2) <= 50);

        // Settings round-trip for beam_size, asr_rolling_context, adaptive_endpoint, gtcrn_mic_denoiser, peer_vad_min_silence_ms
        core::Settings s2;
        CHECK(s2.mic_noise_suppression == 1);
        CHECK(s2.whisper_dynamic_ctx == true);
        CHECK(s2.tts_sherpa_threads == 4);
        CHECK(s2.tts_sherpa_steps == 5);
        CHECK(s2.asr_rolling_context == false);
        CHECK(s2.adaptive_endpoint == false);
        CHECK(s2.gtcrn_mic_denoiser == false);
        s2.whisper_beam_size       = 3;
        s2.asr_rolling_context     = true;
        s2.adaptive_endpoint       = true;
        s2.gtcrn_mic_denoiser      = true;
        s2.peer_vad_min_silence_ms = 720;
        const auto tmp2 = (std::filesystem::temp_directory_path() / "vrc_rtt_selftest_s2t.ini").string();
        CHECK(s2.save(tmp2));
        core::Settings l2;
        CHECK(l2.load(tmp2));
        std::error_code ec2;
        std::filesystem::remove(tmp2, ec2);
        CHECK(l2.whisper_beam_size == 3);
        CHECK(l2.asr_rolling_context == true);
        CHECK(l2.adaptive_endpoint == true);
        CHECK(l2.gtcrn_mic_denoiser == true);
        CHECK(l2.peer_vad_min_silence_ms == 720);
    }

    // 7. Polyphase 44.1kHz resampler, static compact system prompt,
    //    DeepL API payload/endpoint, Sherpa-ONNX helpers, adaptive endpointing, and Phase 2/3 catalog entries
    {
        // Non-integer polyphase resampler (44.1 kHz -> 16 kHz) preserves sine amplitude accurately
        audio::SincResampler rs44;
        rs44.configure(44100, 16000);
        std::vector<float> in44(4410); // 100 ms of 440 Hz sine
        for (std::size_t i = 0; i < in44.size(); ++i) {
            in44[i] = 0.25f * std::sin(2.0f * 3.1415926f * 440.0f * static_cast<float>(i) / 44100.0f);
        }
        std::vector<float> out16;
        rs44.process(in44, out16);
        CHECK(out16.size() >= 1540 && out16.size() <= 1620);
        const auto lv44 = audio::measure_levels(out16);
        CHECK(lv44.rms > 0.14f && lv44.rms < 0.21f);

        // Compact local chat prompt keeps `system` static across different glossary hits (100% KV prefix reuse)
        core::Settings sc;
        sc.my_language     = "ru";
        sc.target_language = "ja";
        core::Glossary gc;
        gc.entries.push_back({"ru", "ja", "фуллтрек", "フルトラ", true, false, true});
        const auto m_a = translate::build_chat_messages({core::UtteranceDirection::outgoing, "Привет", {}, {}}, sc, gc, true);
        const auto m_b = translate::build_chat_messages({core::UtteranceDirection::outgoing, "Надеваю фуллтрек", {}, {}}, sc, gc, true);
        CHECK((*m_a.as_array())[0].find("content")->as_string() == (*m_b.as_array())[0].find("content")->as_string());
        CHECK((*m_b.as_array())[1].find("content")->as_string().find("フルトラ") != std::string::npos);

        // DeepL endpoint selection & payload mapping
        CHECK(translate::deepl_endpoint_url("abc-123:fx") == "https://api-free.deepl.com/v2/translate");
        CHECK(translate::deepl_endpoint_url("pro-key-999") == "https://api.deepl.com/v2/translate");
        CHECK(translate::map_deepl_lang_code("zh", true) == "ZH-HANS");
        CHECK(translate::map_deepl_lang_code("zh-tw", true) == "ZH-HANT");
        CHECK(translate::map_deepl_lang_code("en", true) == "EN-US");
        CHECK(translate::map_deepl_lang_code("en", false) == "EN");
        core::Settings dl_s;
        dl_s.my_language     = "ru";
        dl_s.target_language = "ja";
        dl_s.tone            = core::TonePreset::polite;
        const auto dl_p      = translate::build_deepl_payload({core::UtteranceDirection::outgoing, "Привет", {}, {}}, dl_s);
        CHECK(dl_p.find("target_lang")->as_string() == "JA");
        CHECK(dl_p.find("source_lang")->as_string() == "RU");
        CHECK(dl_p.find("formality")->as_string() == "prefer_more");

        // Sherpa-ONNX classifier & SenseVoice language normalization
        CHECK(asr::classify_sherpa_asr_id("sherpa-sensevoice-int8") == asr::SherpaAsrKind::sense_voice);
        CHECK(asr::classify_sherpa_asr_id("sherpa-parakeet-ja-int8") == asr::SherpaAsrKind::parakeet);
        CHECK(asr::classify_sherpa_asr_id("sherpa-moonshine-ja") == asr::SherpaAsrKind::moonshine);
        CHECK(asr::normalize_sherpa_lang_code("<|ja|>") == "ja");
        CHECK(asr::normalize_sherpa_lang_code("<|yue|>") == "zh");
        CHECK(asr::normalize_sherpa_lang_code("<|nospeech|>").empty());
        CHECK(asr::normalize_sensevoice_lang("zh") == "zh");
        CHECK(asr::normalize_sensevoice_lang("zh-tw") == "zh");
        CHECK(asr::normalize_sensevoice_lang("ja") == "ja");
        CHECK(asr::normalize_sensevoice_lang("ko") == "ko");
        CHECK(asr::normalize_sensevoice_lang("en") == "en");
        CHECK(asr::normalize_sensevoice_lang("yue") == "yue");
        CHECK(asr::normalize_sensevoice_lang("auto") == "auto");
        CHECK(asr::normalize_sensevoice_lang("") == "auto");
        CHECK(asr::normalize_sensevoice_lang("ru") == "auto");

        // Locked-language script guard (blocks cross-language leaks while preserving loanwords)
        CHECK(asr::matches_locked_asr_script("警察出来了。", "zh"));
        CHECK(asr::matches_locked_asr_script("啊，又reset了。", "zh"));
        CHECK(asr::matches_locked_asr_script("OK，你先。", "zh"));
        CHECK(asr::matches_locked_asr_script("100%", "zh"));
        CHECK(!asr::matches_locked_asr_script("Sorry.", "zh"));
        CHECK(!asr::matches_locked_asr_script("Buenos días", "zh"));
        CHECK(!asr::matches_locked_asr_script("é isso", "zh"));
        CHECK(!asr::matches_locked_asr_script("배가 오죠?", "zh"));
        CHECK(!asr::matches_locked_asr_script("재겠다对。", "zh"));
        CHECK(!asr::matches_locked_asr_script("좋啊と。", "zh"));
        CHECK(!asr::matches_locked_asr_script("क्या अच्छे वाले", "zh"));
        CHECK(!asr::matches_locked_asr_script("ありますね。", "zh"));
        CHECK(asr::matches_locked_asr_script("すごいね", "ja"));
        CHECK(asr::matches_locked_asr_script("大丈夫", "ja"));
        CHECK(asr::matches_locked_asr_script("OKですね", "ja"));
        CHECK(!asr::matches_locked_asr_script("Good morning.", "ja"));
        CHECK(!asr::matches_locked_asr_script("배가 오죠?", "ja"));
        CHECK(asr::matches_locked_asr_script("안녕하세요", "ko"));
        CHECK(!asr::matches_locked_asr_script("Hello", "ko"));
        CHECK(asr::matches_locked_asr_script("Привет, VRChat!", "ru"));
        CHECK(asr::matches_locked_asr_script("Привіт", "uk"));
        CHECK(!asr::matches_locked_asr_script("Bueno.", "ru"));
        CHECK(asr::matches_locked_asr_script("Buenos días", "es"));
        CHECK(!asr::matches_locked_asr_script("你好", "en"));
        CHECK(asr::matches_locked_asr_script("Sorry.", "auto"));

        // Adaptive fast endpointing triggers earlier on crisp short replies (<1.8s)
        {
            asr::VadSegmenter seg;
            std::vector<std::vector<float>> done;
            asr::VadParams vp{};
            vp.threshold         = 0.5f;
            vp.min_speech_ms     = 96;
            vp.min_silence_ms    = 450; // 15 windows normally; adaptive ~315ms = 10 windows!
            vp.emit_partials     = false;
            vp.adaptive_endpoint = true;
            seg.configure(vp, {
                .evaluate_probs = [](std::span<const float> s, std::vector<float>& probs) {
                    const std::size_t nw = s.size() / 512;
                    probs.resize(nw);
                    for (std::size_t i = 0; i < nw; ++i) {
                        probs[i] = audio::measure_levels(s.subspan(i * 512, 512)).rms > 0.05f ? 0.95f : 0.02f;
                    }
                },
                .reset_vad_state       = [] {},
                .on_speech_start       = nullptr,
                .on_partial_audio      = nullptr,
                .on_utterance_complete = [&](std::vector<float> u) { done.push_back(std::move(u)); },
            });
            std::vector<float> short_word(512 * 10, 0.2f);   // 320 ms crisp reply
            std::vector<float> short_sil(512 * 11, 0.0f);    // 352 ms (< 450 ms, >= 315 ms!)
            seg.push_samples(short_word);
            seg.push_samples(short_sil);
            CHECK(done.size() == 1);
        }

        // Phase 2 & 3 catalog presence & metadata checks
        core::ModelManager mm;
        CHECK(mm.find("gemma-4-e4b-it-q4") != nullptr);
        CHECK(mm.find("llama-runtime-cuda13") != nullptr);
        CHECK(mm.find("sherpa-runtime") != nullptr);
        CHECK(!core::ModelManager::is_tts_enabled_sherpa_path(""));
        CHECK(!core::ModelManager::is_tts_enabled_sherpa_path(
            "C:\\models\\sherpa-onnx-v2.0.3-win-x64-shared-MT-Release-no-tts-lib\\lib\\sherpa-onnx-c-api.dll"));
        CHECK(core::ModelManager::is_tts_enabled_sherpa_path(
            "C:\\models\\sherpa-onnx-v2.0.3-win-x64-shared-MT-Release-lib\\lib\\sherpa-onnx-c-api.dll"));
        CHECK(mm.find("ten-vad") != nullptr);
        CHECK(mm.find("dpdfnet-baseline") != nullptr);
        CHECK(mm.find("ced-mini-tagger") != nullptr);
        CHECK(mm.find("gtcrn-denoiser") != nullptr);
        CHECK(mm.find("sherpa-gigaam-v4-ru-en") != nullptr &&
              mm.find("sherpa-gigaam-v4-ru-en")->supports_language("ru") &&
              mm.find("sherpa-gigaam-v4-ru-en")->supports_language("en"));
        CHECK(asr::classify_sherpa_asr_id("sherpa-gigaam-v4-ru-en") == asr::SherpaAsrKind::gigaam);
        CHECK(mm.find("sherpa-sensevoice-int8") != nullptr && mm.find("sherpa-sensevoice-int8")->supports_language("ja") &&
              mm.find("sherpa-sensevoice-int8")->supports_language("ko"));

        // Standalone "виар" -> "VR" while "виарчат" -> "VRChat" (never over-expanding VR into VRChat)
        {
            const auto gd = core::Glossary::defaults();
            CHECK(core::normalize_asr_text("Я играю в виар сегодня", "ru", gd) == "Я играю в VR сегодня");
            CHECK(core::normalize_asr_text("Заходи в виарчат", "ru", gd) == "Заходи в VRChat");
        }

        // Native in-process `.tar.bz2` extraction + path traversal safety
        {
            auto append_tar_entry = [](std::vector<unsigned char>& tar, std::string_view name, std::string_view body) {
                unsigned char hdr[512]{};
                const std::size_t nlen = (std::min)(name.size(), std::size_t{99});
                std::memcpy(hdr, name.data(), nlen);
                std::snprintf(reinterpret_cast<char*>(hdr + 100), 8, "%07o", 0644);
                std::snprintf(reinterpret_cast<char*>(hdr + 108), 8, "%07o", 0);
                std::snprintf(reinterpret_cast<char*>(hdr + 116), 8, "%07o", 0);
                std::snprintf(reinterpret_cast<char*>(hdr + 124), 12, "%011llo", static_cast<unsigned long long>(body.size()));
                std::snprintf(reinterpret_cast<char*>(hdr + 136), 12, "%011o", 0);
                std::memset(hdr + 148, ' ', 8);
                hdr[156] = '0';
                std::memcpy(hdr + 257, "ustar", 6);
                hdr[263] = '0';
                hdr[264] = '0';
                unsigned int sum = 0;
                for (int i = 0; i < 512; ++i) { sum += hdr[i]; }
                std::snprintf(reinterpret_cast<char*>(hdr + 148), 7, "%06o", sum);
                hdr[154] = '\0';
                hdr[155] = ' ';
                tar.insert(tar.end(), hdr, hdr + 512);
                tar.insert(tar.end(), reinterpret_cast<const unsigned char*>(body.data()),
                           reinterpret_cast<const unsigned char*>(body.data()) + body.size());
                const std::size_t pad = (512u - (body.size() % 512u)) % 512u;
                tar.insert(tar.end(), pad, 0);
            };
            std::vector<unsigned char> tar_raw;
            append_tar_entry(tar_raw, "pkg/lib/hello.txt", "sherpa-ok-123");
            append_tar_entry(tar_raw, "../evil.txt", "must-not-escape");
            tar_raw.insert(tar_raw.end(), 1024, 0);

            unsigned int bz_len = static_cast<unsigned int>(tar_raw.size() + 1024u);
            std::vector<char> bz_buf(bz_len);
            const int bz_rc = BZ2_bzBuffToBuffCompress(
                bz_buf.data(), &bz_len,
                reinterpret_cast<char*>(tar_raw.data()), static_cast<unsigned int>(tar_raw.size()),
                1, 0, 0);
            CHECK(bz_rc == BZ_OK);

            const auto tmp_base = std::filesystem::temp_directory_path() / "vrc_rtt_tarbz2_selftest";
            std::error_code ec;
            std::filesystem::remove_all(tmp_base, ec);
            std::filesystem::create_directories(tmp_base, ec);
            const auto bz_path  = tmp_base / "sample.tar.bz2";
            const auto out_dir  = tmp_base / "out";
            {
                std::ofstream f(bz_path, std::ios::binary | std::ios::trunc);
                f.write(bz_buf.data(), static_cast<std::streamsize>(bz_len));
            }
            std::string ext_err;
            CHECK(core::extract_archive(core::text::narrow(bz_path.wstring()),
                                        core::text::narrow(out_dir.wstring()),
                                        &ext_err));
            const auto extracted_file = out_dir / "pkg" / "lib" / "hello.txt";
            CHECK(std::filesystem::is_regular_file(extracted_file, ec));
            CHECK(!std::filesystem::exists(tmp_base / "evil.txt", ec));
            std::ifstream rf(extracted_file, std::ios::binary);
            const std::string got((std::istreambuf_iterator<char>(rf)), std::istreambuf_iterator<char>());
            CHECK(got == "sherpa-ok-123");
            std::filesystem::remove_all(tmp_base, ec);
        }
    }
}

void test_vr_overlay_logic()
{
    using namespace vrctt::core;
    using namespace strata;

    const auto near_f = [](float a, float b, float eps = 1e-3f) { return std::abs(a - b) <= eps; };
    const auto near_v = [&](vr_vec3 a, vr_vec3 b, float eps = 1e-3f) {
        return near_f(a.x, b.x, eps) && near_f(a.y, b.y, eps) && near_f(a.z, b.z, eps);
    };

    // 1. Strata vr_types pose composition & inverse identity
    {
        const vr_pose a{{1.2f, -0.5f, 2.3f}, vr_quat_from_euler_deg(25.0f, -40.0f, 15.0f)};
        const vr_pose inv = vr_pose_inverse(a);
        const vr_pose id  = vr_pose_mul(a, inv);
        CHECK(near_v(id.position, {0.0f, 0.0f, 0.0f}, 1e-3f));
        CHECK(near_f(std::abs(id.orientation.w), 1.0f, 1e-3f));

        vr_panel p_legacy{};
        p_legacy.head_locked = true;
        CHECK(p_legacy.effective_anchor() == vr_anchor::hmd);
        vr_panel p_arm{};
        p_arm.anchor = vr_anchor::left_hand;
        CHECK(p_arm.effective_anchor() == vr_anchor::left_hand);
    }

    // 2. Euler -> Quat -> Euler round-trip (used when World grab-move persists to settings.ini)
    {
        const float cases[][3] = {
            {0.0f, 0.0f, 0.0f},
            {15.0f, -60.0f, 10.0f},
            {-35.0f, 135.0f, -25.0f},
            {45.0f, -170.0f, 30.0f},
        };
        for (const auto& ang : cases) {
            VrTransformConfig in{};
            in.pos_x     = 0.5f;
            in.pos_y     = 1.4f;
            in.pos_z     = -1.2f;
            in.rot_pitch = ang[0];
            in.rot_yaw   = ang[1];
            in.rot_roll  = ang[2];
            in.width_m   = 0.72f;
            in.curvature = 0.12f;

            const vr_pose           p1  = compose_vr_pose(in);
            const VrTransformConfig out = extract_world_transform(p1, in.width_m, in.curvature);
            const vr_pose           p2  = compose_vr_pose(out);
            CHECK(near_v(p1.position, p2.position, 1e-3f));
            const float qdot = std::abs(p1.orientation.x * p2.orientation.x +
                                        p1.orientation.y * p2.orientation.y +
                                        p1.orientation.z * p2.orientation.z +
                                        p1.orientation.w * p2.orientation.w);
            CHECK(qdot > 0.999f);
        }
    }

    // 3. Place in front of HMD (level with horizon, facing viewer even when HMD is pitched or rotated)
    {
        const vr_pose hmd{{1.0f, 1.6f, 2.0f}, vr_quat_from_euler_deg(-30.0f, -90.0f, 0.0f)};
        const vr_pose placed = place_in_front_of_hmd(hmd, 1.2f, -0.1f);
        CHECK(near_v(placed.position, {2.2f, 1.5f, 2.0f}, 1e-2f));
        CHECK(vr_facing_hmd_dot(placed, hmd) > 0.99f);
    }

    // 4. Arm presets mirror cleanly between left & right hand
    {
        const auto l = vr_arm_preset(VrAnchorMode::left_arm, VrArmPreset::inner_wrist);
        const auto r = vr_arm_preset(VrAnchorMode::right_arm, VrArmPreset::inner_wrist);
        CHECK(near_f(l.pos_x, -r.pos_x));
        CHECK(near_f(l.rot_yaw, -r.rot_yaw));
        CHECK(near_f(l.rot_roll, -r.rot_roll));
        CHECK(near_f(l.pos_y, r.pos_y));
        CHECK(near_f(l.width_m, r.width_m));
    }

    // 5. Wrist gaze-fade dot product & opacity curve
    {
        const vr_pose hmd{{0.0f, 1.6f, 0.0f}, {}};
        const vr_pose facing{{0.0f, 1.6f, -0.5f}, {}};
        const vr_pose away{{0.0f, 1.6f, -0.5f}, vr_quat_from_euler_deg(0.0f, 180.0f, 0.0f)};
        CHECK(vr_facing_hmd_dot(facing, hmd) > 0.99f);
        CHECK(vr_facing_hmd_dot(away, hmd) < -0.99f);

        const float a_hi  = compute_gaze_fade_target(0.95f, 0.90f, 0.08f);
        const float a_mid = compute_gaze_fade_target(0.52f, 0.90f, 0.08f);
        const float a_lo  = compute_gaze_fade_target(0.10f, 0.90f, 0.08f);
        CHECK(near_f(a_hi, 0.90f));
        CHECK(near_f(a_lo, 0.08f));
        CHECK(a_mid > a_lo && a_mid < a_hi);
    }

    // 6. Smooth follow converges cleanly without teleporting after initialization
    {
        VrSmoothFollower follower;
        const auto       cfg = default_vr_transform(VrAnchorMode::face_smooth);
        const vr_pose    hmd0{{0.0f, 1.6f, 0.0f}, {}};
        const vr_pose    p0 = follower.step(hmd0, cfg, 0.016f, 6.0f);
        CHECK(follower.initialized());
        CHECK(near_f(p0.position.z, cfg.pos_z, 1e-2f));

        const vr_pose hmd1{{0.0f, 1.6f, 0.0f}, vr_quat_from_euler_deg(0.0f, 90.0f, 0.0f)};
        const vr_pose p1 = follower.step(hmd1, cfg, 0.016f, 6.0f);
        CHECK(std::abs(p1.position.x - p0.position.x) > 0.01f);
        CHECK(std::abs(p1.position.x - cfg.pos_z) > 0.3f);

        vr_pose p_conv = p1;
        for (int i = 0; i < 120; ++i) {
            p_conv = follower.step(hmd1, cfg, 0.016f, 6.0f);
        }
        CHECK(near_f(p_conv.position.x, cfg.pos_z, 0.03f));
        CHECK(near_f(p_conv.position.z, 0.0f, 0.03f));
    }

    // 7. World Grab-to-Move state machine (grab, move, joystick push/pull, release)
    {
        VrWorldGrabber grabber;
        vr_pose        panel{{0.0f, 1.4f, -1.5f}, {}};

        std::array<VrGrabController, 2> c{};
        c[1].tracked     = true;
        c[1].hit         = true;
        c[1].aim         = {{0.2f, 1.2f, -0.3f}, {}};
        c[1].grab_button = true;

        auto r0 = grabber.step(false, c, panel, 0.016f);
        CHECK(!r0.grabbing && !grabber.grabbing());

        c[1].grab_button = false;
        (void)grabber.step(true, c, panel, 0.016f);
        c[1].grab_button = true;
        auto r1 = grabber.step(true, c, panel, 0.016f);
        CHECK(r1.grabbing && r1.hand_index == 1);

        c[1].aim.position.x += 0.5f;
        c[1].joystick_y = 1.0f;
        auto r2 = grabber.step(true, c, panel, 0.5f);
        CHECK(r2.grabbing && r2.pose_changed);
        CHECK(near_f(r2.pose.position.x, 0.5f, 1e-2f));
        CHECK(r2.pose.position.z < panel.position.z - 0.4f);
        panel = r2.pose;

        c[1].grab_button = false;
        auto r3 = grabber.step(true, c, panel, 0.016f);
        CHECK(!r3.grabbing && r3.just_released && !grabber.grabbing());
    }

    // 8. Settings INI round-trip for all VR overlay settings & per-anchor transforms
    {
        const auto tmp = (std::filesystem::temp_directory_path() / "vrc_rtt_selftest_vr.ini").string();
        Settings s_out;
        s_out.vr_overlay_enabled          = true;
        s_out.vr_overlay_anchor           = VrAnchorMode::left_arm;
        s_out.vr_overlay_opacity          = 0.77f;
        s_out.vr_overlay_font_delta       = 1;
        s_out.vr_overlay_gaze_fade        = false;
        s_out.vr_overlay_gaze_min_opacity = 0.22f;
        s_out.vr_overlay_smooth_speed     = 9.5f;
        s_out.vr_overlay_auto_hide_sec    = 12;
        s_out.vr_overlay_world_grab       = true;
        s_out.vr_transforms[static_cast<std::size_t>(VrAnchorMode::world)] = {
            .pos_x = 0.42f, .pos_y = 1.55f, .pos_z = -1.80f,
            .rot_pitch = 5.5f, .rot_yaw = -22.25f, .rot_roll = 1.5f,
            .width_m = 0.88f, .curvature = 0.25f,
        };
        CHECK(s_out.save(tmp));

        Settings s_in;
        CHECK(s_in.load(tmp));
        CHECK(s_in.vr_overlay_enabled == true);
        CHECK(s_in.vr_overlay_anchor == VrAnchorMode::left_arm);
        CHECK(near_f(s_in.vr_overlay_opacity, 0.77f, 0.01f));
        CHECK(s_in.vr_overlay_font_delta == 1);
        CHECK(s_in.vr_overlay_gaze_fade == false);
        CHECK(near_f(s_in.vr_overlay_gaze_min_opacity, 0.22f, 0.01f));
        CHECK(near_f(s_in.vr_overlay_smooth_speed, 9.5f, 0.05f));
        CHECK(s_in.vr_overlay_auto_hide_sec == 12);
        CHECK(s_in.vr_overlay_world_grab == true);
        const auto& wt = s_in.vr_transforms[static_cast<std::size_t>(VrAnchorMode::world)];
        CHECK(near_f(wt.pos_x, 0.42f) && near_f(wt.pos_y, 1.55f) && near_f(wt.pos_z, -1.80f));
        CHECK(near_f(wt.rot_pitch, 5.5f, 0.05f) && near_f(wt.rot_yaw, -22.25f, 0.05f) && near_f(wt.rot_roll, 1.5f, 0.05f));
        CHECK(near_f(wt.width_m, 0.88f) && near_f(wt.curvature, 0.25f));

        std::error_code ec;
        std::filesystem::remove(tmp, ec);
    }
}

} // namespace

void test_flight_recorder()
{
    using namespace vrctt;

    // 1. Stereo correlation sanity checks (identical = +1, inverted = -1, orthogonal = 0)
    {
        std::vector<float> identical;
        std::vector<float> inverted;
        std::vector<float> ortho;
        for (int i = 0; i < 480; ++i) {
            const float s = std::sin(2.0f * 3.1415926f * 440.0f * static_cast<float>(i) / 48000.0f);
            const float c = std::cos(2.0f * 3.1415926f * 440.0f * static_cast<float>(i) / 48000.0f);
            identical.push_back(s);
            identical.push_back(s);
            inverted.push_back(s);
            inverted.push_back(-s);
            ortho.push_back(s);
            ortho.push_back(c);
        }
        CHECK(audio::compute_stereo_correlation(identical, 2) > 0.99f);
        CHECK(audio::compute_stereo_correlation(inverted, 2) < -0.99f);
        CHECK(std::abs(audio::compute_stereo_correlation(ortho, 2)) < 0.05f);
        CHECK(audio::compute_stereo_correlation(identical, 1) == 1.0f);
    }

    std::error_code ec;
    const auto tmp_root = std::filesystem::temp_directory_path(ec) / "vrc_rtt_flight_recorder_test";
    std::filesystem::remove_all(tmp_root, ec);
    const std::string root_utf8 = core::text::narrow(tmp_root.wstring());

    // 2. IEEE Float32 WAV writer preserves ultra-quiet (-50 dBFS) signal cleanly
    {
        const std::string wav_path = core::paths::join(root_utf8, "quiet_f32.wav");
        std::vector<float> quiet_stereo(960 * 2, 0.0f);
        for (std::size_t i = 0; i < 960; ++i) {
            quiet_stereo[i * 2]     = 0.003f; // ~ -50 dBFS
            quiet_stereo[i * 2 + 1] = -0.0015f;
        }
        CHECK(audio::write_wav_float32(wav_path, quiet_stereo, 48000, 2));
        std::ifstream is(std::filesystem::path{core::text::widen(wav_path)}, std::ios::binary);
        CHECK(static_cast<bool>(is));
        char hdr[58]{};
        is.read(hdr, sizeof(hdr));
        CHECK(std::string_view(hdr, 4) == "RIFF");
        CHECK(std::string_view(hdr + 8, 4) == "WAVE");
        CHECK(std::string_view(hdr + 12, 4) == "fmt ");
        const std::uint16_t fmt_tag = static_cast<std::uint16_t>(
            static_cast<unsigned char>(hdr[20]) | (static_cast<unsigned char>(hdr[21]) << 8));
        CHECK(fmt_tag == 3u); // WAVE_FORMAT_IEEE_FLOAT
        CHECK(std::string_view(hdr + 38, 4) == "fact");
        CHECK(std::string_view(hdr + 50, 4) == "data");
        float sample0 = 0.0f;
        float sample1 = 0.0f;
        is.read(reinterpret_cast<char*>(&sample0), 4);
        is.read(reinterpret_cast<char*>(&sample1), 4);
        CHECK(std::abs(sample0 - 0.003f) < 1e-6f);
        CHECK(std::abs(sample1 + 0.0015f) < 1e-6f);
    }

    // 3. Mode A (Ring Buffer + Muted Mic Privacy + Incident Clip + Tagging) & Mode B (Continuous Session)
    {
        audio::FlightRecorder rec;
        audio::FlightRecorderConfig cfg{};
        cfg.root_dir          = root_utf8;
        cfg.ring_enabled      = true;
        cfg.ring_seconds      = 15;
        cfg.include_mic       = true;
        cfg.session_quality   = audio::RecorderSessionQuality::compact_16k_mono;
        cfg.max_disk_mb       = 512;
        cfg.session_chunk_sec = 60;
        rec.configure(cfg);

        CHECK(rec.active_peer_tap());
        CHECK(rec.active_mic_tap());

        // Push 1 second of 48 kHz stereo peer audio + 1 second of MUTED mic audio (must be zeroed!)
        std::vector<float> peer_blk(4800 * 2, 0.12f);
        std::vector<float> mic_blk(4800, 0.75f);
        for (int i = 0; i < 10; ++i) {
            rec.push_raw_peer(peer_blk, 48000, 2);
            rec.push_raw_mic(mic_blk, 48000, 1, /*muted=*/true);
            rec.record_vad_frame(false, 0.12f, 0.85f, true);
        }
        rec.record_event({0, "asr_final", "peer", "こんにちは", {}, "ja", 120.0});
        rec.record_event({0, "translation", "peer", "こんにちは", "Привет", "HY-MT3", 210.0});

        core::Json snap = core::Json::object();
        snap.set("peer_vad_threshold", 0.38);
        CHECK(rec.save_incident_clip("Quiet Test", snap));
        rec.wait_idle_for_tests();

        const auto st1 = rec.status();
        CHECK(st1.incidents_count == 1);
        CHECK(!st1.last_clip_dir.empty());
        CHECK(st1.last_clip_tag == "quiet_test");

        const auto clip_dir = std::filesystem::path{core::text::widen(st1.last_clip_dir)};
        const auto peer_wav = clip_dir / "peer_raw_48000Hz_2ch_f32.wav";
        const auto mic_wav  = clip_dir / "mic_raw_48000Hz_1ch_f32.wav";
        const auto snap_js  = clip_dir / "snapshot.json";
        CHECK(std::filesystem::is_regular_file(peer_wav, ec));
        CHECK(std::filesystem::is_regular_file(mic_wav, ec));
        CHECK(std::filesystem::is_regular_file(snap_js, ec));

        // Verify muted mic WAV contains strictly zeros (privacy guarantee!)
        {
            std::ifstream mis(mic_wav, std::ios::binary);
            mis.seekg(58, std::ios::beg);
            float max_abs = 0.0f;
            float v       = 0.0f;
            while (mis.read(reinterpret_cast<char*>(&v), 4)) {
                max_abs = std::max(max_abs, std::abs(v));
            }
            CHECK(max_abs == 0.0f);
        }

        // Retag latest incident clip and verify JSON update
        CHECK(rec.tag_last_incident("speech_over_music"));
        rec.wait_idle_for_tests();
        CHECK(rec.status().last_clip_tag == "speech_over_music");
        {
            std::ifstream sis(snap_js, std::ios::binary);
            std::string   raw((std::istreambuf_iterator<char>(sis)), std::istreambuf_iterator<char>());
            const auto    parsed = core::Json::parse(raw);
            CHECK(parsed.has_value());
            CHECK(parsed->find("tag") != nullptr && parsed->find("tag")->as_string() == "speech_over_music");
            CHECK(parsed->find("events") != nullptr && parsed->find("events")->as_array()->size() == 2);
        }

        // Mode B: Continuous session recording
        CHECK(rec.start_session(snap));
        for (int i = 0; i < 4; ++i) {
            rec.push_raw_peer(peer_blk, 48000, 2);
            rec.push_raw_mic(mic_blk, 48000, 1, /*muted=*/false);
        }
        rec.record_event({0, "asr_filtered", "peer", "[Music]", {}, "hallucination_blocklist", 95.0});
        rec.stop_session();
        rec.wait_idle_for_tests();

        const auto st2 = rec.status();
        CHECK(!st2.session_active);
        CHECK(st2.sessions_count == 1);
        CHECK(st2.disk_used_mb > 0.0);

        // Verify session WAV + events.jsonl exist
        bool found_peer_part = false;
        bool found_events    = false;
        for (const auto& entry : std::filesystem::recursive_directory_iterator(tmp_root / "sessions", ec)) {
            const std::string fn = core::text::narrow(entry.path().filename().wstring());
            if (fn == "peer_part001.wav") { found_peer_part = true; }
            if (fn == "events.jsonl") { found_events = true; }
        }
        CHECK(found_peer_part);
        CHECK(found_events);

        // Privacy purge removes both incidents and sessions
        rec.delete_all_recordings_async();
        rec.wait_idle_for_tests();
        const auto st3 = rec.status();
        CHECK(st3.incidents_count == 0);
        CHECK(st3.sessions_count == 0);
        CHECK(st3.last_clip_dir.empty());
    }

    // 4. Settings INI persistence round-trip for Flight Recorder fields
    {
        const std::string ini_path = core::paths::join(root_utf8, "rec_settings.ini");
        core::Settings s_out;
        s_out.recorder_ring_enabled        = true;
        s_out.recorder_ring_seconds        = 60;
        s_out.recorder_include_mic         = true;
        s_out.recorder_clip_hotkey_enabled = false;
        s_out.recorder_clip_chord          = {strata::key::f8, true, false, true};
        s_out.recorder_session_quality     = 1;
        s_out.recorder_max_disk_mb         = 4096;
        CHECK(s_out.save(ini_path));

        core::Settings s_in;
        CHECK(s_in.load(ini_path));
        CHECK(s_in.recorder_ring_enabled == true);
        CHECK(s_in.recorder_ring_seconds == 60);
        CHECK(s_in.recorder_include_mic == true);
        CHECK(s_in.recorder_clip_hotkey_enabled == false);
        CHECK(s_in.recorder_clip_chord.key == strata::key::f8);
        CHECK(s_in.recorder_clip_chord.ctrl && !s_in.recorder_clip_chord.shift && s_in.recorder_clip_chord.alt);
        CHECK(s_in.recorder_session_quality == 1);
        CHECK(s_in.recorder_max_disk_mb == 4096);
    }

    std::filesystem::remove_all(tmp_root, ec);
}

void test_phase3a_agc_cjk_and_fragments()
{
    using namespace vrctt;

    // 1. StreamingAgc lifts whisper-quiet (-42 dBFS) voice bursts without boosting steady ambient floor
    {
        audio::StreamingAgc agc;
        agc.configure(0.095f, 10.0f);

        // 0.6s steady quiet ambient floor (~0.0006 RMS)
        std::vector<float> floor_blk(320, 0.0006f);
        for (int i = 0; i < 30; ++i) {
            std::vector<float> tmp = floor_blk;
            agc.process_inplace(tmp);
        }
        CHECK(agc.current_gain() <= 1.2f); // Never amplifies steady background floor!

        // 0.5s quiet voice burst (~0.008 RMS = -42 dBFS)
        float lifted_rms = 0.0f;
        for (int i = 0; i < 25; ++i) {
            std::vector<float> speech(320);
            for (int k = 0; k < 320; ++k) {
                speech[k] = 0.011f * std::sin(2.0f * 3.1415926f * 260.0f * static_cast<float>(i * 320 + k) / 16000.0f);
            }
            agc.process_inplace(speech);
            lifted_rms = audio::measure_levels(speech).rms;
        }
        CHECK(agc.current_gain() >= 5.0f);
        CHECK(lifted_rms >= 0.055f); // Lifted squarely into Silero VAD sweet spot
    }

    // 2. CJK stray-space cleanup (fixes SenseVoice intra-word Japanese spaces while preserving Latin spacing)
    {
        const auto g = core::Glossary::defaults();
        CHECK(core::normalize_asr_text("お 客 さ んとも 調整", "ja", g) == "お客さんとも調整");
        CHECK(core::normalize_asr_text("今 の 自分 の 価覚", "ja", g) == "今の自分の価覚");
        CHECK(core::normalize_asr_text("VRChat で 遊ぶ", "ja", g) == "VRChat で遊ぶ");
        CHECK(core::normalize_asr_text("买的 宝锋 DM32", "zh", g) == "买的宝锋 DM32");
    }

    // 3. Clipped single-char fragment filter + cross-language universal loanwords
    {
        const auto g = core::Glossary::defaults();
        CHECK(!asr::filter_asr_output("す。", 0.1f, g.blocked_hallucinations).keep);
        CHECK(!asr::filter_asr_output("で。", 0.1f, g.blocked_hallucinations).keep);
        CHECK(!asr::filter_asr_output("С", 0.1f, g.blocked_hallucinations).keep);
        CHECK(asr::filter_asr_output("好。", 0.1f, g.blocked_hallucinations).keep);
        CHECK(asr::filter_asr_output("Я.", 0.1f, g.blocked_hallucinations).keep);
        CHECK(asr::filter_asr_output("はい。", 0.1f, g.blocked_hallucinations).keep);
        CHECK(asr::matches_locked_asr_script("Okay.", "ru"));
        CHECK(asr::matches_locked_asr_script("GG!", "ja"));
        CHECK(!asr::matches_locked_asr_script("Today, someone I get assist.", "ru"));
    }

    // 4. STFT Stereo Center-Focus preserves centered voice (L==R) while attenuating hard-panned side chatter
    {
        audio::StereoCenterFocus cf;
        cf.set_level(2); // Focused

        std::vector<float> centered(4096 * 2, 0.0f);
        std::vector<float> left_only(4096 * 2, 0.0f);
        for (int i = 0; i < 4096; ++i) {
            const float s = 0.25f * std::sin(2.0f * 3.1415926f * 500.0f * static_cast<float>(i) / 48000.0f);
            centered[static_cast<std::size_t>(i) * 2]      = s;
            centered[static_cast<std::size_t>(i) * 2 + 1]  = s;
            left_only[static_cast<std::size_t>(i) * 2]     = s * 2.0f; // Same mono average energy as centered, 100% left-panned
            left_only[static_cast<std::size_t>(i) * 2 + 1] = 0.0f;
        }
        std::vector<float> out_c, out_l;
        cf.process_stereo_to_mono(centered, 2, 1.0f, out_c);
        cf.reset();
        cf.process_stereo_to_mono(left_only, 2, 1.0f, out_l);
        CHECK(out_c.size() >= 3000 && out_l.size() >= 3000);
        // Compare steady-state tail RMS (after initial overlap ramp)
        const float rms_c = audio::measure_levels({out_c.data() + 1024, out_c.size() - 1024}).rms;
        const float rms_l = audio::measure_levels({out_l.data() + 1024, out_l.size() - 1024}).rms;
        CHECK(rms_c > 0.16f);             // Centered voice passes at near-unity (~0.177 RMS)
        CHECK(rms_l < rms_c * 0.40f);     // Hard-panned off-axis speaker attenuated by >8 dB
    }
}

int main()
{
    test_utf8_and_chatbox_split();
    test_json_and_resilient();
    test_osc_roundtrip();
    test_resampler_and_vad();
    test_hallucination_and_prompts();
    test_env_mask_and_models();
    test_screen_bounds_clamping();
    test_process_loopback_probe();
    test_s2t_recovery_and_isolation();
    test_providers_and_presets();
    test_cache_echo_guard_and_models_list();
    test_noise_oscquery_tts_and_profiles();
    test_perf_optimizations_and_human_speech();
    test_vr_overlay_logic();
    test_flight_recorder();
    test_phase3a_agc_cjk_and_fragments();

    // Optional live integration test (triggered via VRC_RTT_LIVE_AIVIS_EXE / VRC_RTT_LIVE_7Z env vars)
    {
        using namespace vrctt;
        wchar_t wbuf[1024]{};
        if (const DWORD n = ::GetEnvironmentVariableW(L"VRC_RTT_LIVE_AIVIS_EXE", wbuf, 1024); n > 0 && n < 1024) {
            const std::string aivis_exe = core::text::narrow(std::wstring_view{wbuf, n});
            core::Settings     s;
            core::EnvConfig    env;
            core::Glossary     gl;
            core::ModelManager mm;
            s.tts_provider            = 2;
            s.tts_voicevox_url        = "http://127.0.0.1:10131";
            s.tts_voice.clear();
            s.tts_sidecar_enabled     = true;
            s.tts_sidecar_exe         = aivis_exe;
            s.tts_sidecar_args        = "--use_gpu --host 127.0.0.1 --port 10131";
            s.tts_sidecar_health_url  = "http://127.0.0.1:10131/version";

            pipeline::Coordinator coord{s, env, gl, mm};
            coord.fetch_remote_tts_voices_async(true);
            for (int i = 0; i < 650; ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                if (!coord.remote_tts_voices_snapshot().loading) { break; }
            }
            const auto rv = coord.remote_tts_voices_snapshot();
            std::printf("[LIVE] Load Voices: count=%zu err='%s'\n", rv.voices.size(), rv.error.c_str());
            for (const auto& v : rv.voices) {
                std::printf("  - id=%s label=%s\n", v.id.c_str(), v.label.c_str());
            }
            CHECK(!rv.loading);
            CHECK(rv.error.empty());
            CHECK(!rv.voices.empty());
            CHECK(coord.snapshot().tts_sidecar_running);
            CHECK(audio::tts_sidecar_matches_endpoint(coord.snapshot().tts_sidecar_health_url, "http://127.0.0.1:10131"));
            coord.stop_tts_sidecar();
            CHECK(!coord.snapshot().tts_sidecar_running);
        }
        if (const DWORD n = ::GetEnvironmentVariableW(L"VRC_RTT_LIVE_7Z", wbuf, 1024); n > 0 && n < 1024) {
            const std::string arc = core::text::narrow(std::wstring_view{wbuf, n});
            std::error_code   ec;
            const auto        out_dir = std::filesystem::temp_directory_path(ec) / "vrc_rtt_live_7z_test";
            std::filesystem::remove_all(out_dir, ec);
            std::string ext_err;
            const bool  ok = core::extract_archive(arc, core::text::narrow(out_dir.wstring()), &ext_err);
            std::printf("[LIVE] extract_archive(.7z): ok=%d err='%s'\n", ok ? 1 : 0, ext_err.c_str());
            CHECK(ok);
            CHECK(std::filesystem::is_regular_file(out_dir / "Windows-x64" / "run.exe", ec));
            std::filesystem::remove_all(out_dir, ec);
        }
    }

    if (g_failed == 0) {
        std::printf("vrc_rtt_selftest: ALL CHECKS PASSED\n");
        return 0;
    }
    std::fprintf(stderr, "vrc_rtt_selftest: %d CHECK(S) FAILED\n", g_failed);
    return 1;
}
