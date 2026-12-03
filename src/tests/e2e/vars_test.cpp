#include "engine/interface/i_vars.hpp"
#include "tests/e2e/modules.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>

namespace {

using namespace zigzag;

// A fresh set of variables from vars.dll for every test.
class Vars : public testing::Test {
protected:
    void SetUp() override {
        factory = e2e::interfaceOf<IVarsFactory>("vars", kVarsFactoryInterface);
        ASSERT_NE(factory, nullptr);
        vars = factory->createVars();
        ASSERT_NE(vars, nullptr);

        ASSERT_TRUE(vars->define({.name = "speed", .description = "how fast", .defaultValue = 5.0f, .minimum = 0.0f, .maximum = 10.0f}));
        ASSERT_TRUE(vars->define({.name = "count", .defaultValue = 3, .minimum = 1.0f, .maximum = 8.0f}));
        ASSERT_TRUE(vars->define({.name = "enabled", .defaultValue = true}));
        ASSERT_TRUE(vars->define({.name = "mode", .defaultValue = std::string{"easy"}, .choices = {"easy", "hard"}}));
    }

    // A file in the system's temp folder, removed afterwards.
    std::string tempFile(const std::string& name, const std::string& content) {
        const std::filesystem::path path = std::filesystem::temp_directory_path() / ("zigzag_vars_" + name);
        std::ofstream{path} << content;
        files.push_back(path);
        return path.string();
    }

    void TearDown() override {
        for (const auto& path : files) {
            std::filesystem::remove(path);
        }
    }

    IVarsFactory* factory = nullptr;
    IVars* vars = nullptr;
    std::vector<std::filesystem::path> files;
};

TEST_F(Vars, StartsWithItsDefault) {
    EXPECT_FLOAT_EQ(vars->getFloat("speed"), 5.0f);
    EXPECT_EQ(vars->getInt("count"), 3);
    EXPECT_TRUE(vars->getBool("enabled"));
    EXPECT_EQ(vars->getString("mode"), "easy");
    const VarInfo_t info = vars->info("speed").value();
    EXPECT_EQ(info.source, EVarSource::kDefault);
    EXPECT_EQ(info.desc.description, "how fast");
}

TEST_F(Vars, UnknownNamesGiveZero) {
    EXPECT_FALSE(vars->defined("nothing"));
    EXPECT_EQ(vars->getInt("nothing"), 0);
    EXPECT_EQ(vars->getString("nothing"), "");
    EXPECT_FALSE(vars->info("nothing").has_value());
}

TEST_F(Vars, BadDefinitionsAreRefused) {
    EXPECT_FALSE(vars->define({.name = "", .defaultValue = 1}));
    EXPECT_FALSE(vars->define({.name = "two words", .defaultValue = 1}));
    EXPECT_FALSE(vars->define({.name = "out_of_range", .defaultValue = 50, .maximum = 10.0f}));
    EXPECT_FALSE(vars->define({.name = "help", .defaultValue = 1})) << "a command has that name";
    EXPECT_TRUE(vars->define({.name = "speed", .defaultValue = 1.0f})) << "same name and type again is fine";
    EXPECT_FLOAT_EQ(vars->getFloat("speed"), 5.0f) << "and changes nothing";
    EXPECT_FALSE(vars->define({.name = "speed", .defaultValue = 1})) << "another type is not";
}

TEST_F(Vars, ANewValueWaitsForCommit) {
    ASSERT_TRUE(vars->set("speed", 7.5f));
    EXPECT_FLOAT_EQ(vars->getFloat("speed"), 5.0f) << "nothing changes in the middle of a tick";
    EXPECT_EQ(vars->commit(), 1u);
    EXPECT_FLOAT_EQ(vars->getFloat("speed"), 7.5f);
    EXPECT_EQ(vars->info("speed")->source, EVarSource::kUser);
    EXPECT_EQ(vars->commit(), 0u);
}

TEST_F(Vars, BadValuesAreRefusedWithAReason) {
    EXPECT_FALSE(vars->set("speed", 11.0f));
    EXPECT_FALSE(vars->set("speed", -1.0f));
    EXPECT_FALSE(vars->setString("count", "many"));
    EXPECT_FALSE(vars->set("count", 2.5f)) << "an int does not take half";
    EXPECT_FALSE(vars->setString("mode", "impossible"));
    EXPECT_FALSE(vars->setString("enabled", "maybe"));
    EXPECT_EQ(vars->set("nothing", 1).error(), "unknown variable");
    EXPECT_EQ(vars->commit(), 0u);
}

TEST_F(Vars, ValuesConvertBetweenTypes) {
    ASSERT_TRUE(vars->set("speed", 2));  // int -> float
    ASSERT_TRUE(vars->setString("count", "4"));
    ASSERT_TRUE(vars->setString("enabled", "off"));
    vars->commit();
    EXPECT_FLOAT_EQ(vars->getFloat("speed"), 2.0f);
    EXPECT_EQ(vars->getInt("speed"), 2);
    EXPECT_EQ(vars->getString("count"), "4");
    EXPECT_FLOAT_EQ(vars->getFloat("count"), 4.0f);
    EXPECT_FALSE(vars->getBool("enabled"));
    EXPECT_EQ(vars->getInt("enabled"), 0);
    EXPECT_TRUE(vars->getBool("count"));
}

TEST_F(Vars, TheHighestLayerWinsAndSaysWhoItIs) {
    ASSERT_TRUE(vars->set("count", 2, EVarSource::kConfig));
    ASSERT_TRUE(vars->set("count", 4, EVarSource::kLaunch));
    vars->commit();
    EXPECT_EQ(vars->getInt("count"), 4);
    EXPECT_EQ(vars->info("count")->source, EVarSource::kLaunch);

    ASSERT_TRUE(vars->set("count", 6, EVarSource::kServer));
    ASSERT_TRUE(vars->set("count", 5, EVarSource::kUser));
    vars->commit();
    EXPECT_EQ(vars->getInt("count"), 6) << "the server's value beats the user's";

    vars->clear("count", EVarSource::kServer);
    vars->commit();
    EXPECT_EQ(vars->getInt("count"), 5);
    vars->clearSource(EVarSource::kUser);
    vars->clear("count", EVarSource::kLaunch);
    vars->commit();
    EXPECT_EQ(vars->getInt("count"), 2);
    EXPECT_EQ(vars->info("count")->source, EVarSource::kConfig);
}

TEST_F(Vars, ValuesReadBeforeTheDefinitionArePickedUp) {
    ASSERT_TRUE(vars->setString("game_lives", "7", EVarSource::kConfig)) << "a config file is read before the game defines its variables";
    EXPECT_FALSE(vars->defined("game_lives"));
    ASSERT_TRUE(vars->define({.name = "game_lives", .defaultValue = 3}));
    EXPECT_EQ(vars->getInt("game_lives"), 7) << "no commit needed: nobody saw another value";
    EXPECT_EQ(vars->info("game_lives")->source, EVarSource::kConfig);
}

TEST_F(Vars, ChangeCallbacksGetOldAndNewValue) {
    struct Seen_t {
        int calls = 0;
        float oldValue = 0.0f;
        float newValue = 0.0f;
        std::string name;
    } seen;
    const VarChangeFn callback = [](const VarChange_t& change, void* user) {
        auto* into = static_cast<Seen_t*>(user);
        ++into->calls;
        into->name = change.name;
        if (change.name == "speed") {
            into->oldValue = std::get<float>(*change.oldValue);
            into->newValue = std::get<float>(*change.value);
        }
    };
    vars->onChange("speed", callback, &seen);

    vars->set("speed", 1.0f);
    vars->set("speed", 2.0f);  // only the last request counts
    vars->set("count", 5);     // another variable: this callback does not hear it
    vars->commit();
    EXPECT_EQ(seen.calls, 1);
    EXPECT_FLOAT_EQ(seen.oldValue, 5.0f);
    EXPECT_FLOAT_EQ(seen.newValue, 2.0f);

    vars->set("speed", 2.0f);  // same value: no change
    vars->commit();
    EXPECT_EQ(seen.calls, 1);

    vars->removeOnChange(callback, &seen);
    vars->onChange("", callback, &seen);  // every variable
    vars->set("count", 6);
    vars->commit();
    EXPECT_EQ(seen.calls, 2);
    EXPECT_EQ(seen.name, "count");
}

TEST_F(Vars, LatchedValuesWaitForTheirOwnCommit) {
    ASSERT_TRUE(vars->define({.name = "map_size", .defaultValue = 64, .flags = EVarFlags::kLatched}));
    vars->set("map_size", 128);
    EXPECT_EQ(vars->commit(), 0u);
    EXPECT_EQ(vars->getInt("map_size"), 64);
    EXPECT_TRUE(vars->info("map_size")->latchedPending);

    EXPECT_EQ(vars->commitLatched(), 1u);
    EXPECT_EQ(vars->getInt("map_size"), 128);
    EXPECT_FALSE(vars->info("map_size")->latchedPending);
}

TEST_F(Vars, CheatVariablesNeedPermission) {
    ASSERT_TRUE(vars->define({.name = "god", .defaultValue = false, .flags = EVarFlags::kCheat}));
    EXPECT_FALSE(vars->cheatsAllowed());
    EXPECT_EQ(vars->set("god", true).error(), "cheats are not allowed");
    EXPECT_TRUE(vars->set("god", true, EVarSource::kServer)) << "the server may always decide";
    vars->clear("god", EVarSource::kServer);

    vars->setCheatsAllowed(true);
    ASSERT_TRUE(vars->set("god", true));
    vars->commit();
    EXPECT_TRUE(vars->getBool("god"));

    vars->setCheatsAllowed(false);  // drops what was set under cheats
    vars->commit();
    EXPECT_FALSE(vars->getBool("god"));
}

TEST_F(Vars, ReadOnlyIsChangedOnlyByCode) {
    ASSERT_TRUE(vars->define({.name = "version", .defaultValue = std::string{"1.0"}, .flags = EVarFlags::kReadOnly}));
    EXPECT_EQ(vars->setString("version", "hacked").error(), "read-only");
    EXPECT_FALSE(vars->setString("version", "hacked", EVarSource::kConfig));
    ASSERT_TRUE(vars->setString("version", "1.1", EVarSource::kDefault));
    vars->commit();
    EXPECT_EQ(vars->getString("version"), "1.1");
}

TEST_F(Vars, ConsoleShowsAndSetsVariables) {
    EXPECT_EQ(vars->execute("speed"), "speed = \"5\" (default \"5\", from default) - how fast");
    EXPECT_EQ(vars->execute("speed 8"), "");
    EXPECT_EQ(vars->execute("count 2; mode hard"), "") << "; separates statements";
    vars->commit();
    EXPECT_FLOAT_EQ(vars->getFloat("speed"), 8.0f);
    EXPECT_EQ(vars->getInt("count"), 2);
    EXPECT_EQ(vars->getString("mode"), "hard");

    EXPECT_EQ(vars->execute("speed 99"), "error: speed: maximum is 10");
    EXPECT_EQ(vars->execute("warp 9"), "unknown command or variable: warp");
    EXPECT_EQ(vars->execute("   "), "");

    EXPECT_EQ(vars->execute("reset speed"), "");
    vars->commit();
    EXPECT_FLOAT_EQ(vars->getFloat("speed"), 5.0f);
}

TEST_F(Vars, AGameAddsItsOwnCommands) {
    std::vector<std::string> received;
    ASSERT_TRUE(vars->defineCommand("give", "give <item> <count>", [](std::span<const std::string> args, void* user) {
        static_cast<std::vector<std::string>*>(user)->assign(args.begin(), args.end());
        return std::string{"given"};
    }, &received));
    EXPECT_FALSE(vars->defineCommand("give", "", [](std::span<const std::string>, void*) { return std::string{}; }, nullptr));
    EXPECT_FALSE(vars->defineCommand("speed", "", [](std::span<const std::string>, void*) { return std::string{}; }, nullptr));

    EXPECT_EQ(vars->execute("give \"long sword\" 2; speed"), "given\nspeed = \"5\" (default \"5\", from default) - how fast");
    EXPECT_EQ(received, (std::vector<std::string>{"long sword", "2"})) << "quotes keep a space inside one argument";
}

TEST_F(Vars, HelpAndCompletionListByPrefix) {
    EXPECT_EQ(vars->complete("co"), (std::vector<std::string>{"count"}));
    EXPECT_EQ(vars->complete("he"), (std::vector<std::string>{"help"}));
    const std::vector<std::string> all = vars->complete("");
    EXPECT_TRUE(std::ranges::is_sorted(all));
    EXPECT_EQ(all.size(), 7u) << "4 variables + help, profile, reset";

    EXPECT_EQ(vars->execute("help sp"), "speed = \"5\" (default \"5\", from default) - how fast");
    EXPECT_EQ(vars->list("").size(), 4u);
    EXPECT_EQ(vars->list("mo").front().desc.choices.size(), 2u);
}

TEST_F(Vars, AProfileSetsAGroupOfValues) {
    vars->defineProfile("fast", "everything quick", {{"speed", "10"}, {"count", "8"}, {"later", "42"}});
    EXPECT_EQ(vars->profiles(), (std::vector<std::string>{"fast"}));
    EXPECT_FALSE(vars->applyProfile("slow"));
    EXPECT_EQ(vars->execute("profile"), "fast - everything quick");
    EXPECT_EQ(vars->execute("profile fast"), "profile fast applied");
    vars->commit();
    EXPECT_FLOAT_EQ(vars->getFloat("speed"), 10.0f);
    EXPECT_EQ(vars->getInt("count"), 8);

    // A variable the profile names but nobody has defined yet gets its value when it appears.
    ASSERT_TRUE(vars->define({.name = "later", .defaultValue = 0}));
    EXPECT_EQ(vars->getInt("later"), 42);
}

TEST_F(Vars, FilesAreLoadedReloadedAndSaved) {
    const std::string path = tempFile("settings.cfg", "# a comment\nspeed 2.5\n\nmode \"hard\"\ncount 99\nunknown_yet 1\n");
    EXPECT_FALSE(vars->loadFile("/no/such/file.cfg"));
    ASSERT_TRUE(vars->loadFile(path));
    vars->commit();
    EXPECT_FLOAT_EQ(vars->getFloat("speed"), 2.5f);
    EXPECT_EQ(vars->getString("mode"), "hard");
    EXPECT_EQ(vars->getInt("count"), 3) << "99 is out of range: refused, the rest of the file still counts";
    EXPECT_EQ(vars->info("speed")->source, EVarSource::kConfig);

    EXPECT_FALSE(vars->reloadChangedFiles()) << "nothing changed on disk";
    std::ofstream{path} << "count 6\n";
    std::filesystem::last_write_time(path, std::filesystem::last_write_time(path) + std::chrono::seconds(5));
    EXPECT_TRUE(vars->reloadChangedFiles());
    vars->commit();
    EXPECT_EQ(vars->getInt("count"), 6);
    EXPECT_FLOAT_EQ(vars->getFloat("speed"), 5.0f) << "the line is gone from the file, so the value is too";
}

TEST_F(Vars, ArchiveKeepsOnlyWhatDiffersFromTheDefault) {
    ASSERT_TRUE(vars->define({.name = "volume", .defaultValue = 0.5f, .flags = EVarFlags::kArchive}));
    ASSERT_TRUE(vars->define({.name = "player_name", .defaultValue = std::string{"player"}, .flags = EVarFlags::kArchive}));
    ASSERT_TRUE(vars->define({.name = "untouched", .defaultValue = 1, .flags = EVarFlags::kArchive}));
    vars->set("volume", 0.25f);
    vars->setString("player_name", "Ada Lovelace");
    vars->set("speed", 9.0f);  // not kArchive
    vars->commit();

    const std::string path = tempFile("archive.cfg", "");
    ASSERT_TRUE(vars->saveArchive(path));

    // Another set reads it back.
    IVars* other = factory->createVars();
    other->define({.name = "volume", .defaultValue = 0.5f});
    other->define({.name = "player_name", .defaultValue = std::string{"player"}});
    other->define({.name = "untouched", .defaultValue = 1});
    other->define({.name = "speed", .defaultValue = 5.0f});
    ASSERT_TRUE(other->loadFile(path));
    other->commit();
    EXPECT_FLOAT_EQ(other->getFloat("volume"), 0.25f);
    EXPECT_EQ(other->getString("player_name"), "Ada Lovelace");
    EXPECT_EQ(other->info("untouched")->source, EVarSource::kDefault);
    EXPECT_EQ(other->info("speed")->source, EVarSource::kDefault);
}

TEST_F(Vars, LaunchArgumentsWithAPlusAreVariables) {
    const std::vector<std::string> args{"game", "--port=7000", "+speed", "3", "+count", "nine", "+mode", "hard", "+dangling"};
    EXPECT_EQ(vars->applyLaunchArgs(args), 2u) << "count nine is refused";
    vars->commit();
    EXPECT_FLOAT_EQ(vars->getFloat("speed"), 3.0f);
    EXPECT_EQ(vars->getString("mode"), "hard");
    EXPECT_EQ(vars->info("speed")->source, EVarSource::kLaunch);
}

TEST_F(Vars, ReplicatedVariablesTravelAsBytes) {
    IVars* client = factory->createVars();
    for (IVars* side : {vars, client}) {
        ASSERT_TRUE(side->define({.name = "gravity", .defaultValue = 9.8f, .flags = EVarFlags::kReplicated}));
        ASSERT_TRUE(side->define({.name = "round_time", .defaultValue = 120, .flags = EVarFlags::kReplicated}));
    }
    vars->set("gravity", 4.0f);
    vars->commit();

    // A client that joins gets everything.
    ASSERT_TRUE(client->applyReplicated(vars->serializeReplicated(false)));
    client->set("gravity", 1.0f);  // the user may try...
    client->commit();
    EXPECT_FLOAT_EQ(client->getFloat("gravity"), 4.0f) << "...but the server's value wins";
    EXPECT_EQ(client->info("gravity")->source, EVarSource::kServer);
    EXPECT_EQ(client->getInt("round_time"), 120);

    // Afterwards only changes travel.
    EXPECT_TRUE(vars->serializeReplicated(true).empty());
    vars->set("round_time", 90);
    vars->set("speed", 1.0f);  // not replicated
    vars->commit();
    const std::vector<uint8_t> changes = vars->serializeReplicated(true);
    ASSERT_FALSE(changes.empty());
    ASSERT_TRUE(client->applyReplicated(changes));
    client->commit();
    EXPECT_EQ(client->getInt("round_time"), 90);
    EXPECT_FALSE(client->defined("speed"));

    const std::vector<uint8_t> broken{changes.begin(), changes.begin() + 5};
    EXPECT_FALSE(client->applyReplicated(broken));
    EXPECT_FALSE(client->applyReplicated({}));
}

TEST_F(Vars, EachSetIsItsOwn) {
    IVars* other = factory->createVars();
    ASSERT_NE(other, vars);
    EXPECT_FALSE(other->defined("speed"));
    ASSERT_TRUE(other->define({.name = "speed", .defaultValue = 1}));
    other->set("speed", 2);
    other->commit();
    EXPECT_EQ(other->getInt("speed"), 2);
    EXPECT_FLOAT_EQ(vars->getFloat("speed"), 5.0f);
}

}  // namespace
