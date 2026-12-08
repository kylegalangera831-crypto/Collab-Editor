#include <Geode/Geode.hpp>
#include <Geode/modify/EditorPauseLayer.hpp>
#include <Geode/modify/EditorUI.hpp>
#include <Geode/modify/LevelEditorLayer.hpp>
#include <Geode/modify/GameObject.hpp>
#include <Geode/ui/Popup.hpp>
#include <Geode/ui/TextInput.hpp>
#include <ixwebsocket/IXWebSocket.h>
#include <matjson.hpp>
#include <random>
#include <unordered_map>

using namespace geode::prelude;

static std::string SERVER_URL = "ws://127.0.0.1:8080";

static std::string makeUuid() {
    static std::mt19937_64 rng{std::random_device{}()};
    return fmt::format("{:016x}{:016x}", rng(), rng());
}

struct CollabState {
    static CollabState& get() {
        static CollabState instance;
        return instance;
    }

    ix::WebSocket ws;
    bool connected = false;
    bool inRoom = false;
    bool applyingRemote = false;

    std::string roomCode;
    std::string myId;
    std::string myName = "Xenuss";

    LevelEditorLayer* lel = nullptr;
    std::unordered_map<std::string, GameObject*> objects;
    std::unordered_map<std::string, CCNode*> cursors;
    std::unordered_map<std::string, std::string> names;

    CCPoint lastCursorSent = ccp(-99999.f, -99999.f);

    void sendJson(matjson::Value const& val) {
        if (connected) {
            ws.send(val.dump());
        }
    }

    void disconnect() {
        inRoom = false;
        connected = false;
        roomCode.clear();
        objects.clear();
        cursors.clear();
        names.clear();
        ws.stop();
    }
};

class $modify(CollabGameObject, GameObject) {
    struct Fields {
        std::string uuid;
        std::string lastSave;
    };
};

static std::string getObjUuid(GameObject* obj) {
    if (!obj) return "";
    return static_cast<CollabGameObject*>(obj)->m_fields->uuid;
}

static void registerObj(GameObject* obj, std::string const& uuid) {
    auto& state = CollabState::get();
    if (!obj || !state.lel) return;
    auto* cObj = static_cast<CollabGameObject*>(obj);
    cObj->m_fields->uuid = uuid;
    cObj->m_fields->lastSave = std::string(obj->getSaveString(state.lel));
    state.objects[uuid] = obj;
}

static CCNode* getOrCreateCursor(std::string const& peerId) {
    auto& state = CollabState::get();
    if (!state.lel || !state.lel->m_objectLayer) return nullptr;

    if (state.cursors.count(peerId) && state.cursors[peerId]) {
        return state.cursors[peerId];
    }

    auto holder = CCNode::create();
    auto dot = CCDrawNode::create();
    CCPoint tri[3] = { ccp(0, 0), ccp(0, -18), ccp(12, -12) };
    dot->drawPolygon(tri, 3, ccc4f(0.2f, 0.85f, 1.f, 0.95f), 1.f, ccc4f(0, 0, 0, 1));
    holder->addChild(dot);

    std::string displayName = state.names.count(peerId) ? state.names[peerId] : "Builder";
    auto label = CCLabelBMFont::create(displayName.c_str(), "chatFont.fnt");
    label->setScale(0.55f);
    label->setAnchorPoint(ccp(0.f, 1.f));
    label->setPosition(ccp(12.f, -16.f));
    holder->addChild(label);

    state.lel->m_objectLayer->addChild(holder, 9999);
    state.cursors[peerId] = holder;
    return holder;
}

static void handleServerMessage(std::string const& raw) {
    auto parsed = matjson::parse(raw);
    if (!parsed.isOk()) return;
    auto msg = parsed.unwrap();

    auto& state = CollabState::get();
    std::string type = msg["type"].asString().unwrapOr("");

    if (type == "joined") {
        state.inRoom = true;
        state.myId = msg["id"].asString().unwrapOr("");
        state.roomCode = msg["room"].asString().unwrapOr("");
        Notification::create("Joined Room: " + state.roomCode, NotificationIcon::Success)->show();

        if (msg["isHost"].asBool().unwrapOr(false) && state.lel && state.lel->m_objects) {
            for (auto* obj : CCArrayExt<GameObject*>(state.lel->m_objects)) {
                std::string uuid = makeUuid();
                registerObj(obj, uuid);
                matjson::Value addMsg = matjson::makeObject({
                    {"type", "obj_add"},
                    {"uuid", uuid},
                    {"data", std::string(obj->getSaveString(state.lel))}
                });
                state.sendJson(addMsg);
            }
        }
    }
    else if (type == "peer_join") {
        std::string id = msg["id"].asString().unwrapOr("");
        std::string name = msg["name"].asString().unwrapOr("Builder");
        state.names[id] = name;
        Notification::create(name + " joined!", NotificationIcon::Info)->show();
    }
    else if (type == "peer_leave") {
        std::string id = msg["id"].asString().unwrapOr("");
        if (state.cursors.count(id) && state.cursors[id]) {
            state.cursors[id]->removeFromParent();
            state.cursors.erase(id);
        }
        state.names.erase(id);
    }
    else if (type == "cursor") {
        std::string id = msg["id"].asString().unwrapOr("");
        if (id.empty() || id == state.myId) return;
        if (msg.contains("name")) {
            state.names[id] = msg["name"].asString().unwrapOr("Builder");
        }
        float x = static_cast<float>(msg["x"].asDouble().unwrapOr(0.0));
        float y = static_cast<float>(msg["y"].asDouble().unwrapOr(0.0));
        if (auto* cursor = getOrCreateCursor(id)) {
            cursor->setPosition(ccp(x, y));
        }
    }
    else if (type == "obj_add") {
        if (!state.lel) return;
        std::string uuid = msg["uuid"].asString().unwrapOr("");
        std::string data = msg["data"].asString().unwrapOr("");
        if (uuid.empty() || data.empty() || state.objects.count(uuid)) return;

        state.applyingRemote = true;
        auto* arr = state.lel->createObjectsFromString(data.c_str(), true, true);
        if (arr && arr->count() > 0) {
            if (auto* obj = typeinfo_cast<GameObject*>(arr->objectAtIndex(0))) {
                registerObj(obj, uuid);
            }
        }
        state.applyingRemote = false;
    }
    else if (type == "obj_mod") {
        if (!state.lel) return;
        std::string uuid = msg["uuid"].asString().unwrapOr("");
        std::string data = msg["data"].asString().unwrapOr("");
        if (!state.objects.count(uuid)) return;

        state.applyingRemote = true;
        if (auto* oldObj = state.objects[uuid]) {
            state.lel->removeObject(oldObj, true);
            state.objects.erase(uuid);
        }
        auto* arr = state.lel->createObjectsFromString(data.c_str(), true, true);
        if (arr && arr->count() > 0) {
            if (auto* newObj = typeinfo_cast<GameObject*>(arr->objectAtIndex(0))) {
                registerObj(newObj, uuid);
            }
        }
        state.applyingRemote = false;
    }
    else if (type == "obj_del") {
        if (!state.lel) return;
        std::string uuid = msg["uuid"].asString().unwrapOr("");
        if (!state.objects.count(uuid)) return;

        state.applyingRemote = true;
        if (auto* obj = state.objects[uuid]) {
            state.lel->removeObject(obj, true);
        }
        state.objects.erase(uuid);
        state.applyingRemote = false;
    }
}
static void connectAndJoin(std::string const& url, std::string const& roomCode, bool createNew) {
    auto& state = CollabState::get();
    state.disconnect();

    SERVER_URL = url;
    state.ws.setUrl(url);
    state.ws.setOnMessageCallback([roomCode, createNew](const ix::WebSocketMessagePtr& msg) {
        if (msg->type == ix::WebSocketMessageType::Open) {
            Loader::get()->queueInMainThread([roomCode, createNew] {
                auto& s = CollabState::get();
                s.connected = true;
                matjson::Value joinReq = matjson::makeObject({
                    {"type", createNew ? "create" : "join"},
                    {"room", roomCode},
                    {"name", s.myName}
                });
                s.sendJson(joinReq);
            });
        }
        else if (msg->type == ix::WebSocketMessageType::Message) {
            std::string payload = msg->str;
            Loader::get()->queueInMainThread([payload] {
                handleServerMessage(payload);
            });
        }
        else if (msg->type == ix::WebSocketMessageType::Close || msg->type == ix::WebSocketMessageType::Error) {
            Loader::get()->queueInMainThread([] {
                auto& s = CollabState::get();
                if (s.connected || s.inRoom) {
                    Notification::create("Collab disconnected", NotificationIcon::Warning)->show();
                }
                s.connected = false;
                s.inRoom = false;
            });
        }
    });

    state.ws.start();
}

class CollabPopup : public geode::Popup {
protected:
    TextInput* m_urlInput = nullptr;
    TextInput* m_roomInput = nullptr;

    bool setup() override {
        this->setTitle("Live Editor Collab");

        auto& state = CollabState::get();
        auto winSize = m_mainLayer->getContentSize();

        auto statusStr = state.inRoom
            ? fmt::format("Connected | Room: {}", state.roomCode)
            : "Status: Not Connected";
        auto statusLbl = CCLabelBMFont::create(statusStr.c_str(), "goldFont.fnt");
        statusLbl->setScale(0.55f);
        statusLbl->setPosition(ccp(winSize.width / 2.f, winSize.height - 52.f));
        m_mainLayer->addChild(statusLbl);

        m_urlInput = TextInput::create(260.f, "ws://your-server-ip:8080");
        m_urlInput->setString(SERVER_URL);
        m_urlInput->setPosition(ccp(winSize.width / 2.f, winSize.height - 92.f));
        m_mainLayer->addChild(m_urlInput);

        m_roomInput = TextInput::create(160.f, "Room Code");
        m_roomInput->setString(state.roomCode);
        m_roomInput->setPosition(ccp(winSize.width / 2.f, winSize.height - 134.f));
        m_mainLayer->addChild(m_roomInput);

        auto menu = CCMenu::create();
        menu->setPosition(ccp(0.f, 0.f));
        m_mainLayer->addChild(menu);

        auto createSpr = ButtonSprite::create("Create Room", "goldFont.fnt", "GJ_button_01.png", 0.75f);
        auto createBtn = CCMenuItemSpriteExtra::create(createSpr, this, menu_selector(CollabPopup::onCreate));
        createBtn->setPosition(ccp(winSize.width / 2.f - 75.f, 45.f));
        menu->addChild(createBtn);

        auto joinSpr = ButtonSprite::create("Join Room", "goldFont.fnt", "GJ_button_02.png", 0.75f);
        auto joinBtn = CCMenuItemSpriteExtra::create(joinSpr, this, menu_selector(CollabPopup::onJoin));
        joinBtn->setPosition(ccp(winSize.width / 2.f + 75.f, 45.f));
        menu->addChild(joinBtn);

        return true;
    }

    void onCreate(CCObject*) {
        std::string url = m_urlInput->getString();
        if (url.empty()) return;
        connectAndJoin(url, "", true);
        this->onClose(nullptr);
    }

    void onJoin(CCObject*) {
        std::string url = m_urlInput->getString();
        std::string code = m_roomInput->getString();
        if (url.empty() || code.empty()) {
            Notification::create("Enter Server URL and Room Code", NotificationIcon::Error)->show();
            return;
        }
        connectAndJoin(url, code, false);
        this->onClose(nullptr);
    }

public:
    static CollabPopup* create() {
        auto ret = new CollabPopup();
        if (ret && ret->initAnchored(320.f, 220.f)) {
            ret->autorelease();
            return ret;
        }
        CC_SAFE_DELETE(ret);
        return nullptr;
    }
};

class $modify(CollabLevelEditorLayer, LevelEditorLayer) {
    bool init(GJGameLevel* level, bool noUI) {
        if (!LevelEditorLayer::init(level, noUI)) return false;
        auto& state = CollabState::get();
        state.lel = this;
        state.objects.clear();
        state.cursors.clear();
        this->schedule(schedule_selector(CollabLevelEditorLayer::syncTick), 0.08f);
        return true;
    }

    void onExit() {
        CollabState::get().disconnect();
        CollabState::get().lel = nullptr;
        LevelEditorLayer::onExit();
    }

    void addSpecial(GameObject* obj) {
        LevelEditorLayer::addSpecial(obj);
        auto& state = CollabState::get();
        if (!state.inRoom || state.applyingRemote || !obj) return;

        if (getObjUuid(obj).empty()) {
            std::string uuid = makeUuid();
            registerObj(obj, uuid);
            matjson::Value msg = matjson::makeObject({
                {"type", "obj_add"},
                {"uuid", uuid},
                {"data", std::string(obj->getSaveString(this))}
            });
            state.sendJson(msg);
        }
    }

    void removeObject(GameObject* obj, bool noUndo) {
        auto& state = CollabState::get();
        if (state.inRoom && !state.applyingRemote && obj) {
            std::string uuid = getObjUuid(obj);
            if (!uuid.empty()) {
                state.objects.erase(uuid);
                matjson::Value msg = matjson::makeObject({
                    {"type", "obj_del"},
                    {"uuid", uuid}
                });
                state.sendJson(msg);
            }
        }
        LevelEditorLayer::removeObject(obj, noUndo);
    }

    void syncTick(float) {
        auto& state = CollabState::get();
        if (!state.inRoom || state.applyingRemote || !this->m_editorUI) return;

        if (auto* selected = this->m_editorUI->getSelectedObjects()) {
            for (auto* obj : CCArrayExt<GameObject*>(selected)) {
                auto* cObj = static_cast<CollabGameObject*>(obj);
                if (cObj->m_fields->uuid.empty()) continue;

                std::string currentSave = std::string(obj->getSaveString(this));
                if (currentSave != cObj->m_fields->lastSave) {
                    cObj->m_fields->lastSave = currentSave;
                    matjson::Value msg = matjson::makeObject({
                        {"type", "obj_mod"},
                        {"uuid", cObj->m_fields->uuid},
                        {"data", currentSave}
                    });
                    state.sendJson(msg);
                }
            }
        }

        if (this->m_objectLayer) {
            auto winSize = CCDirector::sharedDirector()->getWinSize();
            CCPoint centerWorld = this->m_objectLayer->convertToNodeSpace(ccp(winSize.width / 2.f, winSize.height / 2.f));
            if (ccpDistance(centerWorld, state.lastCursorSent) > 4.f) {
                state.lastCursorSent = centerWorld;
                matjson::Value msg = matjson::makeObject({
                    {"type", "cursor"},
                    {"name", state.myName},
                    {"x", centerWorld.x},
                    {"y", centerWorld.y}
                });
                state.sendJson(msg);
            }
        }
    }
};

class $modify(CollabEditorPauseLayer, EditorPauseLayer) {
    bool init(LevelEditorLayer* lel) {
        if (!EditorPauseLayer::init(lel)) return false;

        if (auto* menu = this->getChildByID("guidelines-menu")) {
            auto spr = ButtonSprite::create("Collab", "goldFont.fnt", "GJ_button_01.png", 0.7f);
            auto btn = CCMenuItemSpriteExtra::create(spr, this, menu_selector(CollabEditorPauseLayer::onCollab));
            menu->addChild(btn);
            menu->updateLayout();
        }
        return true;
    }

    void onCollab(CCObject*) {
        CollabPopup::create()->show();
    }
};
static void connectAndJoin(std::string const& url, std::string const& roomCode, bool createNew) {
    auto& state = CollabState::get();
    state.disconnect();

    SERVER_URL = url;
    state.ws.setUrl(url);
    state.ws.setOnMessageCallback([roomCode, createNew](const ix::WebSocketMessagePtr& msg) {
        if (msg->type == ix::WebSocketMessageType::Open) {
            Loader::get()->queueInMainThread([roomCode, createNew] {
                auto& s = CollabState::get();
                s.connected = true;
                matjson::Value joinReq = matjson::makeObject({
                    {"type", createNew ? "create" : "join"},
                    {"room", roomCode},
                    {"name", s.myName}
                });
                s.sendJson(joinReq);
            });
        }
        else if (msg->type == ix::WebSocketMessageType::Message) {
            std::string payload = msg->str;
            Loader::get()->queueInMainThread([payload] {
                handleServerMessage(payload);
            });
        }
        else if (msg->type == ix::WebSocketMessageType::Close || msg->type == ix::WebSocketMessageType::Error) {
            Loader::get()->queueInMainThread([] {
                auto& s = CollabState::get();
                if (s.connected || s.inRoom) {
                    Notification::create("Collab disconnected", NotificationIcon::Warning)->show();
                }
                s.connected = false;
                s.inRoom = false;
            });
        }
    });

    state.ws.start();
}

class CollabPopup : public geode::Popup {
protected:
    TextInput* m_urlInput = nullptr;
    TextInput* m_roomInput = nullptr;

    bool init() {
        if (!Popup::init(320.f, 220.f)) return false;

        this->setTitle("Live Editor Collab");

        auto& state = CollabState::get();
        auto winSize = m_mainLayer->getContentSize();

        auto statusStr = state.inRoom
            ? fmt::format("Connected | Room: {}", state.roomCode)
            : "Status: Not Connected";
        auto statusLbl = CCLabelBMFont::create(statusStr.c_str(), "goldFont.fnt");
        statusLbl->setScale(0.55f);
        statusLbl->setPosition(ccp(winSize.width / 2.f, winSize.height - 52.f));
        m_mainLayer->addChild(statusLbl);

        m_urlInput = TextInput::create(260.f, "ws://your-server-ip:8080");
        m_urlInput->setString(SERVER_URL);
        m_urlInput->setPosition(ccp(winSize.width / 2.f, winSize.height - 92.f));
        m_mainLayer->addChild(m_urlInput);

        m_roomInput = TextInput::create(160.f, "Room Code");
        m_roomInput->setString(state.roomCode);
        m_roomInput->setPosition(ccp(winSize.width / 2.f, winSize.height - 134.f));
        m_mainLayer->addChild(m_roomInput);

        auto menu = CCMenu::create();
        menu->setPosition(ccp(0.f, 0.f));
        m_mainLayer->addChild(menu);

        auto createSpr = ButtonSprite::create("Create Room", "goldFont.fnt", "GJ_button_01.png", 0.75f);
        auto createBtn = CCMenuItemSpriteExtra::create(createSpr, this, menu_selector(CollabPopup::onCreate));
        createBtn->setPosition(ccp(winSize.width / 2.f - 75.f, 45.f));
        menu->addChild(createBtn);

        auto joinSpr = ButtonSprite::create("Join Room", "goldFont.fnt", "GJ_button_02.png", 0.75f);
        auto joinBtn = CCMenuItemSpriteExtra::create(joinSpr, this, menu_selector(CollabPopup::onJoin));
        joinBtn->setPosition(ccp(winSize.width / 2.f + 75.f, 45.f));
        menu->addChild(joinBtn);

        return true;
    }

    void onCreate(CCObject*) {
        std::string url = m_urlInput->getString();
        if (url.empty()) return;
        connectAndJoin(url, "", true);
        this->onClose(nullptr);
    }

    void onJoin(CCObject*) {
        std::string url = m_urlInput->getString();
        std::string code = m_roomInput->getString();
        if (url.empty() || code.empty()) {
            Notification::create("Enter Server URL and Room Code", NotificationIcon::Error)->show();
            return;
        }
        connectAndJoin(url, code, false);
        this->onClose(nullptr);
    }

public:
    static CollabPopup* create() {
        auto ret = new CollabPopup();
        if (ret && ret->init()) {
            ret->autorelease();
            return ret;
        }
        CC_SAFE_DELETE(ret);
        return nullptr;
    }
};

class $modify(CollabLevelEditorLayer, LevelEditorLayer) {
    bool init(GJGameLevel* level, bool noUI) {
        if (!LevelEditorLayer::init(level, noUI)) return false;
        auto& state = CollabState::get();
        state.lel = this;
        state.objects.clear();
        state.cursors.clear();
        this->schedule(schedule_selector(CollabLevelEditorLayer::syncTick), 0.08f);
        return true;
    }

    void onExit() {
        CollabState::get().disconnect();
        CollabState::get().lel = nullptr;
        LevelEditorLayer::onExit();
    }

    void addSpecial(GameObject* obj) {
        LevelEditorLayer::addSpecial(obj);
        auto& state = CollabState::get();
        if (!state.inRoom || state.applyingRemote || !obj) return;

        if (getObjUuid(obj).empty()) {
            std::string uuid = makeUuid();
            registerObj(obj, uuid);
            matjson::Value msg = matjson::makeObject({
                {"type", "obj_add"},
                {"uuid", uuid},
                {"data", std::string(obj->getSaveString(this))}
            });
            state.sendJson(msg);
        }
    }

    void removeObject(GameObject* obj, bool noUndo) {
        auto& state = CollabState::get();
        if (state.inRoom && !state.applyingRemote && obj) {
            std::string uuid = getObjUuid(obj);
            if (!uuid.empty()) {
                state.objects.erase(uuid);
                matjson::Value msg = matjson::makeObject({
                    {"type", "obj_del"},
                    {"uuid", uuid}
                });
                state.sendJson(msg);
            }
        }
        LevelEditorLayer::removeObject(obj, noUndo);
    }

    void syncTick(float) {
        auto& state = CollabState::get();
        if (!state.inRoom || state.applyingRemote || !this->m_editorUI) return;

        if (auto* selected = this->m_editorUI->getSelectedObjects()) {
            for (auto* obj : CCArrayExt<GameObject*>(selected)) {
                auto* cObj = static_cast<CollabGameObject*>(obj);
                if (cObj->m_fields->uuid.empty()) continue;

                std::string currentSave = std::string(obj->getSaveString(this));
                if (currentSave != cObj->m_fields->lastSave) {
                    cObj->m_fields->lastSave = currentSave;
                    matjson::Value msg = matjson::makeObject({
                        {"type", "obj_mod"},
                        {"uuid", cObj->m_fields->uuid},
                        {"data", currentSave}
                    });
                    state.sendJson(msg);
                }
            }
        }

        if (this->m_objectLayer) {
            auto winSize = CCDirector::sharedDirector()->getWinSize();
            CCPoint centerWorld = this->m_objectLayer->convertToNodeSpace(ccp(winSize.width / 2.f, winSize.height / 2.f));
            if (ccpDistance(centerWorld, state.lastCursorSent) > 4.f) {
                state.lastCursorSent = centerWorld;
                matjson::Value msg = matjson::makeObject({
                    {"type", "cursor"},
                    {"name", state.myName},
                    {"x", centerWorld.x},
                    {"y", centerWorld.y}
                });
                state.sendJson(msg);
            }
        }
    }
};

class $modify(CollabEditorPauseLayer, EditorPauseLayer) {
    bool init(LevelEditorLayer* lel) {
        if (!EditorPauseLayer::init(lel)) return false;

        if (auto* menu = this->getChildByID("guidelines-menu")) {
            auto spr = ButtonSprite::create("Collab", "goldFont.fnt", "GJ_button_01.png", 0.7f);
            auto btn = CCMenuItemSpriteExtra::create(spr, this, menu_selector(CollabEditorPauseLayer::onCollab));
            menu->addChild(btn);
            menu->updateLayout();
        }
        return true;
    }

    void onCollab(CCObject*) {
        CollabPopup::create()->show();
    }
};
