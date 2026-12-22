#ifndef __CATEGORY_MENUS_H__
#define __CATEGORY_MENUS_H__

#include <MenuItemInterface.h>

// Top-level category menus (Wave 0b restructure). Each category hosts the
// existing per-subsystem menus instead of listing everything flat.

class RemotesMenu : public MenuItemInterface {
public:
    RemotesMenu() : MenuItemInterface("Remotes") {}
    void optionsMenu(void) override;
    void drawIcon(float scale) override;
    bool hasTheme() override { return false; }
    const String &themePath() override { return _themePath; }

private:
    String _themePath;
};

class SignalLabMenu : public MenuItemInterface {
public:
    SignalLabMenu() : MenuItemInterface("Signal Lab") {}
    void optionsMenu(void) override;
    void drawIcon(float scale) override;
    bool hasTheme() override { return false; }
    const String &themePath() override { return _themePath; }

private:
    String _themePath;
};

class MediaMenu : public MenuItemInterface {
public:
    MediaMenu() : MenuItemInterface("Media") {}
    void optionsMenu(void) override;
    void drawIcon(float scale) override;
    bool hasTheme() override { return false; }
    const String &themePath() override { return _themePath; }

private:
    String _themePath;
};

class GamesMenu : public MenuItemInterface {
public:
    GamesMenu() : MenuItemInterface("Games") {}
    void optionsMenu(void) override;
    void drawIcon(float scale) override;
    bool hasTheme() override { return false; }
    const String &themePath() override { return _themePath; }

private:
    String _themePath;
};

class MakerMenu : public MenuItemInterface {
public:
    MakerMenu() : MenuItemInterface("Maker Lab") {}
    void optionsMenu(void) override;
    void drawIcon(float scale) override;
    bool hasTheme() override { return false; }
    const String &themePath() override { return _themePath; }

private:
    String _themePath;
};

class AppsMenu : public MenuItemInterface {
public:
    AppsMenu() : MenuItemInterface("Apps") {}
    void optionsMenu(void) override;
    void drawIcon(float scale) override;
    bool hasTheme() override { return false; }
    const String &themePath() override { return _themePath; }

private:
    String _themePath;
};

class SystemMenu : public MenuItemInterface {
public:
    SystemMenu() : MenuItemInterface("System") {}
    void optionsMenu(void) override;
    void drawIcon(float scale) override;
    bool hasTheme() override { return false; }
    const String &themePath() override { return _themePath; }

private:
    String _themePath;
};

#endif
