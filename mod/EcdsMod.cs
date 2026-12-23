// The port's own additions to the game, written against the game's classes:
// menu navigation with the Vita's buttons, the CONTROLS page, the changed
// menu tiles and what photo mode's SUBMIT does.
//
// scripts/build_mod.sh compiles this to mod/ecds_mod.dll, which the eboot
// embeds and loads into the game's Mono (src/game/mod.c). Nothing here is a
// MonoBehaviour: Mod.Frame is called once per frame, before Unity's own.
using System;
using System.Collections.Generic;
using System.IO;
using System.Reflection;
using System.Runtime.CompilerServices;
using UnityEngine;
using Obj = UnityEngine.Object;

namespace ECD
{
    internal static class Native
    {
        [MethodImpl(MethodImplOptions.InternalCall)] public static extern void Log(string s);
        // A finger tap at screen pixels (y down), through the touch queue.
        [MethodImpl(MethodImplOptions.InternalCall)] public static extern void Tap(int x, int y);
        [MethodImpl(MethodImplOptions.InternalCall)] public static extern void Back();
        // bit 0: a menu is up (the pad must not drive); bit 1: our page is up
        // (touches and BACK must not reach the game).
        [MethodImpl(MethodImplOptions.InternalCall)] public static extern void SetMode(int mode);
        [MethodImpl(MethodImplOptions.InternalCall)] public static extern int SavePhoto(byte[] jpg);
        [MethodImpl(MethodImplOptions.InternalCall)] public static extern void OpenUrl(string url);
        // The player chose to hide the on-screen driving controls.
        [MethodImpl(MethodImplOptions.InternalCall)] public static extern int HudHidden();
        // No shaders compiled yet: this start takes minutes.
        [MethodImpl(MethodImplOptions.InternalCall)] public static extern int FirstStart();
        // Makes one compiled method jump to another (MonoMethod pointers).
        [MethodImpl(MethodImplOptions.InternalCall)] public static extern int Detour(IntPtr from, IntPtr to);
    }

    public static class Mod
    {
        // SceCtrlData.buttons
        internal const int SELECT = 1, START = 8, UP = 0x10, RIGHT = 0x20, DOWN = 0x40, LEFT = 0x80,
                           TRIANGLE = 0x1000, CIRCLE = 0x2000, CROSS = 0x4000, SQUARE = 0x8000;
        const string URL = "https://github.com/franciscoclou";

        static int level = -1, sinceLevel, prev, repeatDir;
        static float repeatAt;
        static bool haveManager, resumeAfterPhoto, failed;

        public static void Frame(int buttons, int lx, int ly, int rx, int ry, int touching)
        {
            if (failed) return;
            try { Run(buttons, lx, ly, rx, ry, touching != 0); }
            catch (Exception e)
            {
                Native.Log("exception: " + e);
                if (++errors > 20) { failed = true; Native.SetMode(0); Native.Log("too many errors: switched off"); }
            }
        }
        static int errors; static bool hooked;

        static void Run(int buttons, int lx, int ly, int rx, int ry, bool touching)
        {
            if (!hooked) { hooked = true; Tiles.Hook(); Repair.Hook(); Look.Hook(); }
            int now = Application.loadedLevel;
            if (now != level)
            {
                level = now; sinceLevel = 0;
                Nav.Reset(); Page.Close(); Traffic.Reset(); Repair.Reset(); Look.Reset(); Hud.Reset();
                resumeAfterPhoto = false;
            }
            sinceLevel++;
            Overlay.FirstStartNotice(level < 1 || level == 1 && sinceLevel < 10);
            if (!haveManager)
            {
                // MySingleton creates a stray Manager if asked too early
                haveManager = Obj.FindObjectOfType(typeof(Manager)) != null;
                if (!haveManager) return;
            }
            if (sinceLevel == 1 || sinceLevel == 30) Tiles.Apply();
            if (sinceLevel == 200) foreach (Camera c in Camera.allCameras)
                Native.Log("camera " + c.name + " depth " + c.depth + " mask " + c.cullingMask.ToString("x") + " occlusion " + c.useOcclusionCulling + " far " + c.farClipPlane + " ortho " + c.orthographic + " path " + c.actualRenderingPath);

            Manager m = MySingleton<Manager>.Instance;
            if (m.gameMode == Manager.GameMode.Traffic) Traffic.Install();
            if (m.gameLogic != null) Repair.Watch(m.gameLogic.currentCar);
            bool menu = level > 0 && !Driving(m);
            int down = buttons & ~prev;
            prev = buttons;

            if (Page.IsOpen)
            {
                if ((down & (CIRCLE | CROSS | START)) != 0) { Page.Close(); Nav.Back(); }
                else if (touching && Page.TouchArmed) Page.Close();
                else if (!touching) Page.TouchArmed = true;
                Native.SetMode(3);
                Overlay.Tick();
                return;
            }
            Native.SetMode(menu ? 1 : 0);
            if (resumeAfterPhoto) PhotoResume(m);
            KeepDistance(m, menu);
            if (!menu) { if ((down & CIRCLE) != 0) ResetCar(m); Hud.Tick(m); Look.Frame(m, rx, ry); Nav.Hide(); Overlay.Tick(); return; }
            if (touching) Nav.Hide();

            if (Nav.Palette(lx, ly)) lx = ly = 128;
            int dir = Direction(buttons, lx, ly);
            if (dir != 0) Nav.Move(dir);
            if ((down & CROSS) != 0) Nav.Press();
            if ((down & CIRCLE) != 0) Native.Back();
            Nav.Tick();
            Overlay.Tick();
        }

        // D-pad or left stick, with key repeat (unscaled time: pause menu)
        static int Direction(int b, int lx, int ly)
        {
            int d = b & (UP | DOWN | LEFT | RIGHT);
            if (d == 0)
            {
                int x = lx - 128, y = ly - 128;
                if (Math.Abs(x) > 80 || Math.Abs(y) > 80)
                    d = Math.Abs(x) > Math.Abs(y) ? (x > 0 ? RIGHT : LEFT) : (y > 0 ? DOWN : UP);
            }
            if ((d & (d - 1)) != 0) d = 0;
            float t = Time.realtimeSinceStartup;
            if (d == 0) { repeatDir = 0; return 0; }
            if (d != repeatDir) { repeatDir = d; repeatAt = t + 0.4f; return d; }
            if (t >= repeatAt) { repeatAt = t + 0.13f; return d; }
            return 0;
        }

        // The distance driven (it unlocks cars) is written when a level ends
        // or when Android pauses the app. The Vita does not announce either
        // the PS button or being closed, so write it every 10 s of driving,
        // and when a menu opens.
        static float keepAt; static int kept = -1; static bool wasMenu;
        static void KeepDistance(Manager m, bool menu)
        {
            StatsManager st = m.stats;
            bool opened = menu && !wasMenu;
            wasMenu = menu;
            if (st == null || !st.enabled) return;
            float t = Time.realtimeSinceStartup;
            if (kept < 0) { kept = st.metersDrove; keepAt = t + 10f; }
            if (st.metersDrove == kept || !opened && t < keepAt) return;
            kept = st.metersDrove; keepAt = t + 10f;
            st.SaveDataIntoPlayerPrefs();
            PlayerPrefs.Save();
        }

        static bool Up(Component c) { return c != null && c.gameObject.activeInHierarchy; }

        // In the city with the HUD up and nothing on top of it
        static bool Driving(Manager m)
        {
            GUIGameLogic g = m.guiGameLogic;
            if (g == null || m.guiStoreLogic != null || m.paused) return false;
            if (!Up(g.pnHud)) return false;
            GUIChallangeMode c = m.guiChallangeModeLogic;
            if (c != null && (Up(c.pnPreview) || Up(c.pnFinish))) return false;
            return true;
        }

        // Circle while driving: what the HUD's reset button would do. In time trials
        // and crash challenges the game swaps the usual one for another that
        // goes back to the last checkpoint (GUIChallangeMode.OnCircuitEntered).
        static void ResetCar(Manager m)
        {
            if (m.guiGameLogic == null || m.gameLogic == null) return;     // the loading screen
            if (Hud.CheckpointReset(m)) m.guiGameLogic.RespawnLastCheckpoint();
            else m.guiGameLogic.Reset();
        }

        // ---- photo mode: SUBMIT saves the picture and goes back to driving

        // Runs in place of GUIFacebookScreenshotMode.SubmitScreenshot, which
        // the buttons of the city and of the workshop both call.
        public static void PhotoSubmit(GUIFacebookScreenshotMode gui)
        {
            FieldInfo f = typeof(FacebookScreenshotMode).GetField("_screenshot", BindingFlags.Instance | BindingFlags.NonPublic);
            Texture2D shot = f.GetValue(gui.facebookScreenshot) as Texture2D;
            int rc = -1;
            if (shot != null) rc = Native.SavePhoto(shot.EncodeToJPG(92));
            Overlay.Toast(rc == 0 ? "PHOTO SAVED" : "THE PHOTO COULD NOT BE SAVED");
            // what the game's own way out of photo mode does (CancelScreenshot)
            Manager m = MySingleton<Manager>.Instance;
            if (m.guiCurrentLogic != null && m.guiCurrentLogic.pnAchievements != null)
                NGUITools.SetActive(m.guiCurrentLogic.pnAchievements, false);
            gui.CancelScreenshot();
            if (m.guiGameLogic == null) return;          // workshop: back to its own menu
            if (m.gameLogic != null && m.gameLogic.checkPointPrefab) m.gameLogic.checkPointPrefab.SetActive(true);
            resumeAfterPhoto = true;
        }

        // The camera flies back first; then the game shows the pause menu.
        static void PhotoResume(Manager m)
        {
            GUIGameLogic g = m.guiGameLogic;
            if (g == null) { resumeAfterPhoto = false; return; }
            if (!Up(g.pnPause)) return;
            resumeAfterPhoto = false;
            g.Resume();
        }

        // ---- UNLOCK ALL CARS: distance, collectables, challenges, daily
        // reward and packs all end in the same flag per car. The ids of the
        // cars it unlocked are kept, so that pressing it again takes back
        // those and only those.
        const string UNLOCKED = "ecdsUnlocked";       // "3.17.22"

        public static bool CanRelock { get { return PlayerPrefs.GetString(UNLOCKED, "").Length > 0; } }

        public static bool AllUnlocked()
        {
            foreach (InfoCar i in MySingleton<Manager>.Instance.carsInfoPrefabs) if (!i.isBought) return false;
            return true;
        }

        public static void ToggleUnlock(GameObject go)
        {
            Manager m = MySingleton<Manager>.Instance;
            GUIMenuLogic g = m.guiMenuLogic;
            bool relock = CanRelock;
            List<string> ids = new List<string>();
            if (relock)
            {
                ids.AddRange(PlayerPrefs.GetString(UNLOCKED).Split('.'));
                foreach (InfoCar i in m.carsInfoPrefabs) if (ids.Contains(i.id.ToString())) i.isBought = false;
                PlayerPrefs.DeleteKey(UNLOCKED);
            }
            else
            {
                foreach (InfoCar i in m.carsInfoPrefabs) if (!i.isBought) { ids.Add(i.id.ToString()); i.isBought = true; }
                PlayerPrefs.SetString(UNLOCKED, string.Join(".", ids.ToArray()));
            }
            Native.Log((relock ? "locked again: " : "unlocked: ") + string.Join(" ", ids.ToArray()));
            // also gives back what was earned in the meantime
            bool news = g.LookForNewUnlockedCar();
            NGUITools.SetActive(g.spNewCarUnlocked.gameObject, news);
            foreach (Transform t in g.CarsGrid.transform) t.GetComponent<UISprite>().color = Color.white;
            g.RefreshCarsButtons();
            if (g.currentCar != null)
            {
                InfoCar car = g.currentCar.GetComponent<InfoCar>();
                if (!car.isBought)                    // the chosen car is locked now: back to the first one
                {
                    typeof(GUIMenuLogic).GetField("indexCurrentCarArrayPos", BindingFlags.Instance | BindingFlags.NonPublic).SetValue(g, 0);
                    SettingsManager.SetCurrentCarSelectedId(m.carsInfoPrefabs[0].id);
                    g.PutCar();
                    car = g.currentCar.GetComponent<InfoCar>();
                }
                g.currentCar.SetActive(true);
                g.UpdateUnlocksGUI(car);
            }
            PlayerPrefs.Save();
            Overlay.Toast(relock ? "CARS LOCKED AGAIN" : "ALL CARS UNLOCKED");
            Tiles.DressUnlock(go);
        }

        public static void OpenPage(GameObject go) { Page.Open(); }
        public static void OpenGithub(GameObject go) { Native.OpenUrl(URL); }
    }

    // ---- the tiles we change ---------------------------------------------

    internal static class Tiles
    {
        // The game asks for a Play Store rating after EXIT, NO, and hides the
        // RATE US tile, now CONTROLS, once that was answered.
        public static void Hook()
        {
            const BindingFlags f = BindingFlags.Instance | BindingFlags.Static | BindingFlags.Public | BindingFlags.NonPublic;
            IntPtr nothing = typeof(Tiles).GetMethod("Nothing", f).MethodHandle.Value;
            foreach (string s in new string[] { "ShowRate", "HideRemoveRateButtinIfRated" })
                if (Native.Detour(typeof(GUIMenuLogic).GetMethod(s, f).MethodHandle.Value, nothing) != 0) Native.Log("no hook for " + s);
            if (Native.Detour(typeof(GUIFacebookScreenshotMode).GetMethod("SubmitScreenshot", f).MethodHandle.Value,
                              typeof(Mod).GetMethod("PhotoSubmit", f).MethodHandle.Value) != 0) Native.Log("no hook for SubmitScreenshot");
            if (Native.Detour(typeof(GUIGameLogic).GetMethod("UpdateTasksSprites", f).MethodHandle.Value,
                              typeof(Tiles).GetMethod("TasksSprites", f).MethodHandle.Value) != 0) Native.Log("no hook for UpdateTasksSprites");
        }
        static void Nothing(GUIMenuLogic me) { }

        // The present (a reward is waiting) stays in the menus, not on the
        // screen while driving. In place of GUIGameLogic.UpdateTasksSprites.
        static void TasksSprites(GUIGameLogic me)
        {
            NGUITools.SetActive(me.btTaskCompleteHUD.gameObject, false);
            NGUITools.SetActive(me.btTaskCompletePause.gameObject, MySingleton<Manager>.Instance.taskManager.HasCompletedTasks());
        }

        public static void Apply()
        {
            foreach (Obj o in Resources.FindObjectsOfTypeAll(typeof(GUIMenuButton)))
            {
                GUIMenuButton b = (GUIMenuButton)o;
                // RATE US and MORE GAMES open the Play Store
                if (b.name == "BtRateUs") b.gameObject.SetActive(true);
                if (b.name == "BtRateUs") Change(b, "CONTROLS", Overlay.PAD, Mod.OpenPage);
                else if (b.function == GUIMenuButton.MenuButtonFunction.MoreGames && b.GetComponent<Collider2D>() != null)
                    Change(b, "FRANCISCOCLOU", Overlay.GITHUB, Mod.OpenGithub);
                else continue;
                b.function = GUIMenuButton.MenuButtonFunction.None;
            }
            GUIMenuLogic menu = MySingleton<Manager>.Instance.guiMenuLogic;
            // On a new save REMOVE ADS is where our tile goes; there are no ads here.
            if (menu != null && menu.btRemoveAds != null) menu.btRemoveAds.SetActive(false);
            if (menu != null && menu.rateButton != null) Unlock(menu);
            foreach (Obj o in Resources.FindObjectsOfTypeAll(typeof(GUIGameButton)))
            {
                GUIGameButton b = (GUIGameButton)o;
                if (b.name == "btLeaderboards") Change(b, "CONTROLS", Overlay.PAD, Mod.OpenPage);
                else continue;
                b.function = GUIGameButton.GameButtonFunction.None;
            }
            // the text for the Facebook post
            foreach (Obj o in Resources.FindObjectsOfTypeAll(typeof(GUIFacebookScreenshotMode)))
                foreach (UIInput i in ((Component)o).GetComponentsInChildren(typeof(UIInput), true)) i.gameObject.SetActive(false);
            foreach (Obj o in Resources.FindObjectsOfTypeAll(typeof(CrossPromoPauseNEW)))
            {
                CrossPromoPauseNEW p = (CrossPromoPauseNEW)o;
                if (p.elements != null && p.elements.Length > 0 && p.elements[0] != null) Banner(p.elements[0].gameObject);
            }
        }

        // One more tile in the main menu's free place, left of RESTORE
        // PURCHASES: a copy of CONTROLS. Not there if every car was
        // unlocked by playing.
        static void Unlock(GUIMenuLogic menu)
        {
            Transform from = menu.rateButton.transform, old = from.parent.FindChild("ECDS unlock");
            if (old != null || Mod.AllUnlocked() && !Mod.CanRelock) return;
            GameObject go = (GameObject)Obj.Instantiate(menu.rateButton);
            go.name = "ECDS unlock";
            go.transform.parent = from.parent;
            go.transform.localScale = from.localScale; go.transform.localRotation = from.localRotation;
            UIRect r = go.GetComponent<UIRect>();
            if (r != null) r.SetAnchor((Transform)null);
            Vector3 at = from.position; at.y = menu.restorePurchases.transform.position.y;
            go.transform.position = at;
            DressUnlock(go);
            go.SetActive(true);
        }
        public static void DressUnlock(GameObject go)
        {
            bool undo = Mod.CanRelock;
            Change(go.GetComponent<GUIMenuButton>(), undo ? "LOCK CARS AGAIN" : "UNLOCK ALL CARS", Overlay.UNLOCK, Mod.ToggleUnlock);
            Find(go.transform, "ECDS icon").GetComponent<UITexture>().uvRect = Overlay.Cell(undo ? Overlay.LOCK : Overlay.UNLOCK);
        }
        static Transform Find(Transform t, string name)
        {
            if (t.name == name) return t;
            foreach (Transform c in t) { Transform f = Find(c, name); if (f != null) return f; }
            return null;
        }

        // The pause menu's MORE FREE GAMES banner sets its picture and link
        // again whenever the menu opens, so ours lies on top of it.
        static void Banner(GameObject under)
        {
            UIWidget w = under.GetComponent<UIWidget>();
            if (w == null || under.transform.FindChild("ECDS banner") != null) return;
            UITexture bg = Overlay.Box(under, 0f, 0f, w.width, w.height, Color.black, 210);
            bg.name = "ECDS banner";
            bg.gameObject.AddComponent<BoxCollider2D>().size = new Vector2(w.width, w.height);
            UIEventListener.Get(bg.gameObject).onClick = Mod.OpenGithub;
            UITexture icon = Overlay.Image(bg.gameObject, Overlay.Atlas, Overlay.Cell(Overlay.GITHUB), 0f, -14f, 88, 88, Color.white, 211);
            UILabel l = Overlay.Label(bg.gameObject, "FRANCISCOCLOU", -138f, 62f, 23, UIWidget.Pivot.Left, Color.white, 211);
            bg.gameObject.layer = icon.gameObject.layer = l.gameObject.layer = under.layer;
        }

        // A tile is a dark square with a title and an icon ("Sprite").
        static void Change(Component b, string title, int cell, UIEventListener.VoidDelegate click)
        {
            UIEventListener.Get(b.gameObject).onClick = click;
            foreach (UILabel l in b.GetComponentsInChildren(typeof(UILabel), true))
            {
                UILocalize z = l.GetComponent<UILocalize>();
                if (z != null) z.key = title;      // no such key: shown as it is, in every language
                l.text = title;
            }
            foreach (UISprite sp in b.GetComponentsInChildren(typeof(UISprite), true))
            {
                if (sp.name != "Sprite" || sp.transform.parent.FindChild("ECDS icon") != null) continue;
                Vector3 at = sp.transform.localPosition;
                UITexture t = Overlay.Image(sp.transform.parent.gameObject, Overlay.Atlas, Overlay.Cell(cell), at.x, at.y,
                                            sp.width, sp.height, sp.color, sp.depth);
                t.name = "ECDS icon";
                t.gameObject.layer = sp.gameObject.layer;
                sp.enabled = false;
            }
        }
    }

    // ---- moving through the menus with the buttons -----------------------

    internal static class Nav
    {
        class Item { public GameObject go; public Rect r; }     // screen pixels, y up

        static readonly List<Item> items = new List<Item>();
        static readonly Dictionary<Type, bool> clickable = new Dictionary<Type, bool>();
        static readonly List<GameObject> seen = new List<GameObject>();   // on screen at the last selection
        static GameObject sel;
        static Vector2 last = new Vector2(480f, 272f);
        static bool shown;
        static int tick;

        public static void Reset() { sel = null; shown = false; items.Clear(); Overlay.Frame(false, new Rect()); }

        public static void Hide() { if (shown) { shown = false; Overlay.Frame(false, new Rect()); } }

        // The page over the menu went away: select what was selected
        public static void Back() { if (sel != null) { Scan(); Select(Current()); } }

        static bool Clickable(GameObject go)
        {
            foreach (MonoBehaviour c in go.GetComponents(typeof(MonoBehaviour)))
            {
                if (c == null || !c.enabled) continue;
                Type t = c.GetType();
                bool yes;
                if (!clickable.TryGetValue(t, out yes))
                {
                    const BindingFlags f = BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic;
                    yes = !(c is UIDragScrollView) && !(c is UIDragObject) &&
                          !(c is UIPlaySound) && !(c is UIEventListener) &&
                          (t.GetMethod("OnClick", f) != null || t.GetMethod("OnPress", f) != null);
                    clickable[t] = yes;
                }
                if (yes) return true;
                UIEventListener l = c as UIEventListener;
                if (l != null && (l.onClick != null || l.onPress != null)) return true;
            }
            return false;
        }

        static List<Component> Colliders(UIRoot root)
        {
            List<Component> l = new List<Component>();
            foreach (BoxCollider2D c in root.GetComponentsInChildren(typeof(BoxCollider2D))) if (c.enabled) l.Add(c);
            foreach (BoxCollider c in root.GetComponentsInChildren(typeof(BoxCollider))) if (c.enabled) l.Add(c);
            return l;
        }

        // Collider2D has no bounds in Unity 4.7
        static Bounds Box2D(BoxCollider2D c)
        {
            Transform t = c.transform;
            Vector3 o = c.center, h = c.size * 0.5f;
            Bounds b = new Bounds(t.TransformPoint(o), Vector3.zero);
            for (int i = 0; i < 4; i++)
                b.Encapsulate(t.TransformPoint(o + new Vector3((i & 1) != 0 ? h.x : -h.x, (i & 2) != 0 ? h.y : -h.y, 0f)));
            return b;
        }

        static void Scan()
        {
            items.Clear();
            GameObject hovered = UICamera.hoveredObject;
            RaycastHit hit = UICamera.lastHit;
            foreach (UIRoot root in UIRoot.list)
            {
                if (root == null) continue;
                foreach (Component c in Colliders(root))
                {
                    if (!Clickable(c.gameObject)) continue;
                    UISlider sl = NGUITools.FindInParents<UISlider>(c.gameObject);
                    if (sl != null && sl.gameObject != c.gameObject) continue;   // its thumb
                    Camera cam = NGUITools.FindCameraForLayer(c.gameObject.layer);
                    if (cam == null) continue;
                    Bounds b = c is Collider ? ((Collider)c).bounds : Box2D((BoxCollider2D)c);
                    Vector3 p0 = cam.WorldToScreenPoint(b.min), p1 = cam.WorldToScreenPoint(b.max);
                    float x0 = Mathf.Max(0f, Mathf.Min(p0.x, p1.x)), x1 = Mathf.Min(960f, Mathf.Max(p0.x, p1.x));
                    float y0 = Mathf.Max(0f, Mathf.Min(p0.y, p1.y)), y1 = Mathf.Min(544f, Mathf.Max(p0.y, p1.y));
                    if (x1 - x0 < 8f || y1 - y0 < 8f) continue;
                    if (x1 - x0 > 800f && y1 - y0 > 400f) continue;           // full-screen catchers
                    UIScrollView sv = NGUITools.FindInParents<UIScrollView>(c.gameObject);
                    if (sv != null && sv.panel != null && Clipped(sv, c, cam)) continue;    // Scroll() brings it in
                    // the middle must really reach it: not covered, not clipped
                    if (!UICamera.Raycast(new Vector3((x0 + x1) * 0.5f, (y0 + y1) * 0.5f, 0f)) ||
                        UICamera.hoveredObject != c.gameObject) continue;
                    Item it = new Item();
                    it.go = c.gameObject;
                    it.r = new Rect(x0, y0, x1 - x0, y1 - y0);
                    if (sl != null && sl.backgroundWidget != null)
                    {
                        Vector3[] k = sl.backgroundWidget.worldCorners;
                        Vector3 q0 = cam.WorldToScreenPoint(k[0]), q1 = cam.WorldToScreenPoint(k[2]);
                        it.r = new Rect(q0.x - 4f, y0, q1.x - q0.x + 8f, y1 - y0);
                    }
                    items.Add(it);
                }
            }
            UICamera.hoveredObject = hovered;
            UICamera.lastHit = hit;
        }

        // More than a quarter of it outside its scrolling list
        static bool Clipped(UIScrollView sv, Component c, Camera cam)
        {
            Vector3[] k = sv.panel.worldCorners;
            Vector3 q0 = cam.WorldToScreenPoint(k[0]), q1 = cam.WorldToScreenPoint(k[2]);
            Rect r = ScreenRect(c, cam);
            float w = Mathf.Min(r.xMax, q1.x) - Mathf.Max(r.xMin, q0.x), h = Mathf.Min(r.yMax, q1.y) - Mathf.Max(r.yMin, q0.y);
            return w < r.width * 0.75f || h < r.height * 0.75f;
        }

        static Item Current()
        {
            if (sel != null) foreach (Item i in items) if (i.go == sel) return i;
            return null;
        }

        // Where to start on a screen: its main button, or what is closest to
        // where the player was.
        static Item Start()
        {
            Item best = null; float score = float.MaxValue;
            // Still the same screen (a car pack slid away under the
            // selection): stay close to it.
            int same = 0;
            foreach (Item i in items) if (seen.Contains(i.go)) same++;
            bool stay = shown && same * 2 > items.Count;
            foreach (Item i in items)
            {
                if (stay) goto near;
                GUIGameButton g = i.go.GetComponent<GUIGameButton>();
                if (g != null && g.function == GUIGameButton.GameButtonFunction.Resume) return i;
                GUIMenuButton b = i.go.GetComponent<GUIMenuButton>();
                if (b != null && b.function == GUIMenuButton.MenuButtonFunction.GameModePanel) return i;
            near:
                float d = (i.r.center - last).sqrMagnitude;
                // no main button: rather in a list (cars, credits) than in the title bar
                if (!stay && NGUITools.FindInParents<UIScrollView>(i.go) == null) d += 4000000f;
                if (d < score) { score = d; best = i; }
            }
            return best;
        }

        static void Select(Item i)
        {
            sel = i != null ? i.go : null;
            shown = i != null;
            if (i != null) last = i.r.center;
            Overlay.Frame(shown, i != null ? i.r : new Rect());
            seen.Clear();
            foreach (Item k in items) seen.Add(k.go);
        }

        public static void Move(int dir)
        {
            Scan();
            Item cur = Current();
            if (!shown || cur == null) { Select(cur ?? Start()); return; }

            bool horizontal = dir == Mod.LEFT || dir == Mod.RIGHT;
            UISlider s = horizontal ? NGUITools.FindInParents<UISlider>(cur.go) : null;
            if (s != null)
            {
                s.value = Mathf.Clamp01(s.value + (dir == Mod.RIGHT ? 0.1f : -0.1f));
                GUIGameButton g = cur.go.GetComponent<GUIGameButton>();
                if (g != null && g.function == GUIGameButton.GameButtonFunction.MusicVolumeSlider)
                    MySingleton<Manager>.Instance.guiGameLogic.VolumeChanged(s.value);
                return;
            }

            Item best = null; float score = float.MaxValue;
            Vector2 a = cur.r.center;
            foreach (Item i in items)
            {
                if (i == cur) continue;
                Vector2 b = i.r.center;
                float along = dir == Mod.LEFT ? a.x - b.x : dir == Mod.RIGHT ? b.x - a.x : dir == Mod.UP ? b.y - a.y : a.y - b.y;
                if (along < 6f) continue;
                // distance between the facing sides, and how far off to the side
                float gap = horizontal ? Gap(cur.r.xMin, cur.r.xMax, i.r.xMin, i.r.xMax) : Gap(cur.r.yMin, cur.r.yMax, i.r.yMin, i.r.yMax);
                float off = horizontal ? Gap(cur.r.yMin, cur.r.yMax, i.r.yMin, i.r.yMax) : Gap(cur.r.xMin, cur.r.xMax, i.r.xMin, i.r.xMax);
                float mid = horizontal ? Mathf.Abs(a.y - b.y) : Mathf.Abs(a.x - b.x);
                if (off > gap * 2f + 60f || gap <= 0f && off > 0f) continue;   // beside it, not that way
                float sc = gap + off * 3f + mid * 0.3f;
                if (sc < score) { score = sc; best = i; }
            }
            if (Scroll(cur, dir, best)) return;
            if (best != null) Select(best);
        }

        static Rect ScreenRect(Component c, Camera cam)
        {
            Bounds b = c is Collider ? ((Collider)c).bounds : Box2D((BoxCollider2D)c);
            Vector3 p0 = cam.WorldToScreenPoint(b.min), p1 = cam.WorldToScreenPoint(b.max);
            return new Rect(Mathf.Min(p0.x, p1.x), Mathf.Min(p0.y, p1.y), Mathf.Abs(p1.x - p0.x), Mathf.Abs(p1.y - p0.y));
        }

        // In a scrolling list whose next button that way is out of sight:
        // bring it in and select it.
        static bool Scroll(Item cur, int dir, Item best)
        {
            UIScrollView sv = NGUITools.FindInParents<UIScrollView>(cur.go);
            if (sv == null || sv.panel == null) return false;
            bool horizontal = dir == Mod.LEFT || dir == Mod.RIGHT;
            if (horizontal ? !sv.canMoveHorizontally : !sv.canMoveVertically) return false;
            if (best != null && NGUITools.FindInParents<UIScrollView>(best.go) == sv) return false;
            Camera cam = NGUITools.FindCameraForLayer(cur.go.layer);
            if (cam == null) return false;

            List<Component> l = new List<Component>();
            foreach (BoxCollider2D c in sv.GetComponentsInChildren(typeof(BoxCollider2D))) if (c.enabled) l.Add(c);
            foreach (BoxCollider c in sv.GetComponentsInChildren(typeof(BoxCollider))) if (c.enabled) l.Add(c);
            Component next = null; Rect at = new Rect(); float score = float.MaxValue;
            Vector2 a = cur.r.center;
            foreach (Component c in l)
            {
                if (c.gameObject == cur.go || !Clickable(c.gameObject)) continue;
                Rect r = ScreenRect(c, cam);
                Vector2 b = r.center;
                float along = dir == Mod.LEFT ? a.x - b.x : dir == Mod.RIGHT ? b.x - a.x : dir == Mod.UP ? b.y - a.y : a.y - b.y;
                float side = horizontal ? Mathf.Abs(a.y - b.y) : Mathf.Abs(a.x - b.x);
                if (along < 6f || side > along * 2f + 60f) continue;
                if (along + side * 3f < score) { score = along + side * 3f; next = c; at = r; }
            }
            if (next == null) return false;

            Vector3[] k = sv.panel.worldCorners;
            Vector3 q0 = cam.WorldToScreenPoint(k[0]), q1 = cam.WorldToScreenPoint(k[2]);
            // so far that half of the one after it shows as well
            float mx = at.width * 0.5f + 8f, my = at.height * 0.5f + 8f;
            Vector2 d = Vector2.zero;
            if (horizontal) d.x = dir == Mod.RIGHT ? Mathf.Min(0f, q1.x - mx - at.xMax) : Mathf.Max(0f, q0.x + mx - at.xMin);
            else d.y = dir == Mod.DOWN ? Mathf.Max(0f, q0.y + my - at.yMin) : Mathf.Min(0f, q1.y - my - at.yMax);
            sv.DisableSpring();
            sv.MoveAbsolute(cam.ScreenToWorldPoint(new Vector3(d.x, d.y, 1f)) - cam.ScreenToWorldPoint(new Vector3(0f, 0f, 1f)));
            sv.RestrictWithinBounds(true, sv.canMoveHorizontally, sv.canMoveVertically);
            Item it = new Item();
            it.go = next.gameObject; it.r = ScreenRect(next, cam);
            Select(it);
            return true;
        }

        static float Gap(float a0, float a1, float b0, float b1) { return Mathf.Max(0f, Mathf.Max(b0 - a1, a0 - b1)); }

        public static void Press()
        {
            Scan();
            Item cur = Current();
            if (!shown || cur == null) { Select(cur ?? Start()); return; }
            if (cur.go.GetComponent<UIColorPicker>() != null) return;    // the stick picks
            DoorStarterPack door = cur.go.GetComponent<DoorStarterPack>();
            if (door != null) { Open(door); return; }
            Vector2 c = cur.r.center;
            Native.Tap((int)c.x, (int)(544f - c.y));
        }

        // The starter pack's door, on the second start of a new game, is
        // pushed up with a finger; this is what the game does once it is
        // high enough (OnTriggerExit2D).
        static void Open(DoorStarterPack d)
        {
            typeof(DoorStarterPack).GetField("moveUp", BindingFlags.Instance | BindingFlags.NonPublic).SetValue(d, true);
            Obj.Destroy(d.GetComponent<BoxCollider2D>());
            Obj.Destroy(d.GetComponent<UIDragObject>());
            d.autoOpen.Play();
        }

        // The workshop's palette, while selected: the left stick moves its
        // marker, as a finger would.
        public static bool Palette(int lx, int ly)
        {
            if (!shown || sel == null) return false;
            UIColorPicker p = sel.GetComponent<UIColorPicker>();
            if (p == null) return false;
            float x = (lx - 128) / 127f, y = (128 - ly) / 127f;
            if (x * x + y * y < 0.06f) return true;
            const BindingFlags f = BindingFlags.Instance | BindingFlags.NonPublic;
            UISprite thumb = (UISprite)typeof(UIColorPicker).GetField("thumb", f).GetValue(p);
            UITexture area = (UITexture)typeof(UIColorPicker).GetField("colorSpectrum", f).GetValue(p);
            Vector2 half = (area.localSize - thumb.localSize) * 0.5f;
            float step = area.localSize.x * 0.6f * Mathf.Min(Time.deltaTime, 0.05f);
            Vector3 at = thumb.transform.localPosition;
            at.x = Mathf.Clamp(at.x + x * step, -half.x, half.x);
            at.y = Mathf.Clamp(at.y + y * step, -half.y, half.y);
            thumb.transform.localPosition = at;
            p.value = (Color)typeof(UIColorPicker).GetMethod("GetColor", f).Invoke(p, null);
            return true;
        }

        // Follow the selected button (panels slide), and pick a new one when
        // the screen changed under it.
        public static void Tick()
        {
            if (!shown || ++tick % 6 != 0) return;
            Scan();
            if (items.Count == 0) { Overlay.Frame(false, new Rect()); return; }
            Item cur = Current() ?? Start();
            Select(cur);
        }
    }

    // ---- our own drawing: a camera and an NGUI panel on layer 31 ---------

    internal static class Overlay
    {
        public const int LAYER = 31;
        static GameObject root;
        static Camera cam;
        static GameObject panel;
        static UITexture[] frame;
        static UILabel toast;
        static float toastUntil;
        static Texture2D white_;
        static Texture2D white { get { if (white_ == null) Make(); return white_; } }

        public static GameObject Panel { get { Make(); return panel; } }

        static void Make()
        {
            if (root != null) return;
            root = new GameObject("ECDS overlay");
            Obj.DontDestroyOnLoad(root);
            root.layer = LAYER;
            root.transform.position = new Vector3(0f, -9000f, 0f);
            cam = root.AddComponent<Camera>();
            cam.orthographic = true;
            cam.orthographicSize = 272f;             // one unit is one pixel
            cam.nearClipPlane = -10f; cam.farClipPlane = 10f;
            cam.clearFlags = CameraClearFlags.Nothing;
            cam.cullingMask = 1 << LAYER;
            cam.depth = 90f;
            cam.useOcclusionCulling = false;
            panel = new GameObject("panel");
            panel.layer = LAYER;
            panel.transform.parent = root.transform;
            panel.transform.localPosition = Vector3.zero;
            UIPanel p = panel.AddComponent<UIPanel>();
            p.depth = 1000;
            white_ = new Texture2D(2, 2, TextureFormat.RGBA32, false);
            white_.SetPixels(new Color[] { Color.white, Color.white, Color.white, Color.white });
            white_.Apply();
            Obj.DontDestroyOnLoad(white_);
        }

        public static UITexture Box(GameObject parent, float x, float y, int w, int h, Color c, int depth)
        {
            return Image(parent, white, new Rect(0f, 0f, 1f, 1f), x, y, w, h, c, depth);
        }

        // x, y: centre, in pixels from the middle of the screen, y up
        public static UITexture Image(GameObject parent, Texture t, Rect uv, float x, float y, int w, int h, Color c, int depth)
        {
            UITexture u = NGUITools.AddChild<UITexture>(parent);
            u.gameObject.layer = LAYER;
            u.mainTexture = t;
            u.uvRect = uv;
            u.color = c;
            u.depth = depth;
            u.width = w; u.height = h;
            u.transform.localPosition = new Vector3(x, y, 0f);
            return u;
        }

        static UIFont bitmapFont; static Font ttf;
        static bool FindFont()
        {
            if (bitmapFont != null || ttf != null) return true;
            foreach (Obj o in Resources.FindObjectsOfTypeAll(typeof(UILabel)))
            {
                UILabel l = (UILabel)o;
                if (l.bitmapFont == null && l.trueTypeFont == null) continue;
                bitmapFont = l.bitmapFont; ttf = l.trueTypeFont;
                Native.Log("font: " + l.ambigiousFont + (bitmapFont != null ? " (bitmap)" : " (dynamic)"));
                return true;
            }
            return false;
        }

        public static UILabel Label(GameObject parent, string text, float x, float y, int size, UIWidget.Pivot pivot, Color c, int depth)
        {
            FindFont();
            UILabel l = NGUITools.AddChild<UILabel>(parent);
            l.gameObject.layer = LAYER;
            if (bitmapFont != null) l.bitmapFont = bitmapFont; else l.trueTypeFont = ttf;
            l.fontSize = size;
            l.overflowMethod = UILabel.Overflow.ResizeFreely;
            l.pivot = pivot;
            l.color = c;
            l.depth = depth;
            l.text = text;
            l.transform.localPosition = new Vector3(x, y, 0f);
            return l;
        }

        // The selection: a white border around a button
        public static void Frame(bool on, Rect r)
        {
            if (!on) { if (frame != null && frame[0] != null) foreach (UITexture t in frame) t.gameObject.SetActive(false); return; }
            Make();
            if (frame == null || frame[0] == null)
            {
                frame = new UITexture[4];
                for (int i = 0; i < 4; i++) frame[i] = Box(panel, 0f, 0f, 4, 4, new Color(1f, 0.75f, 0.1f, 1f), 10);
            }
            const int T = 4;
            float x0 = Mathf.Max(0f, r.xMin - 3f) - 480f, x1 = Mathf.Min(960f, r.xMax + 3f) - 480f;
            float y0 = Mathf.Max(0f, r.yMin - 3f) - 272f, y1 = Mathf.Min(544f, r.yMax + 3f) - 272f;
            int w = (int)(x1 - x0), h = (int)(y1 - y0);
            Put(frame[0], (x0 + x1) / 2f, y1 - T / 2f, w, T);
            Put(frame[1], (x0 + x1) / 2f, y0 + T / 2f, w, T);
            Put(frame[2], x0 + T / 2f, (y0 + y1) / 2f, T, h);
            Put(frame[3], x1 - T / 2f, (y0 + y1) / 2f, T, h);
        }
        static void Put(UITexture t, float x, float y, int w, int h)
        {
            if (!t.gameObject.activeSelf) t.gameObject.SetActive(true);
            if (t.width != w) t.width = w;
            if (t.height != h) t.height = h;
            t.transform.localPosition = new Vector3(x, y, 0f);
        }

        // On the LOADING screen of the very first start. The screen stands
        // still while shaders compile, so this has to be drawn before. A
        // picture, because no font is loaded yet.
        static GameObject notice; static int first = -1;
        public static void FirstStartNotice(bool loading)
        {
            if (first == 0) return;
            if (first < 0) { first = Native.FirstStart(); Native.Log("first start: " + first + ", level " + Application.loadedLevel); }
            if (!loading)
            {
                first = 0;
                if (notice != null) { Obj.Destroy(notice); notice = null; }
                return;
            }
            if (first == 0 || notice != null) return;
            Make();
            Texture2D text = Picture("notice.png");
            notice = Image(panel, text, new Rect(0f, 0f, 1f, 1f), 0f, 60f, text.width, text.height, new Color(0.05f, 0.05f, 0.05f, 1f), 5).gameObject;
            cam.enabled = true;
            Native.Log("first start notice");
        }

        public static void Toast(string s)
        {
            Make();
            if (toast == null)
            {
                toast = Label(panel, s, 0f, -200f, 24, UIWidget.Pivot.Center, Color.white, 40);
                toast.effectStyle = UILabel.Effect.Outline;
                toast.effectColor = Color.black;
            }
            toast.text = s;
            toast.gameObject.SetActive(true);
            toastUntil = Time.realtimeSinceStartup + 2.5f;
        }

        public static void Tick()
        {
            // a camera costs time even with nothing in front of it
            if (cam != null) cam.enabled = Page.IsOpen || notice != null || toastUntil > 0f || frame != null && frame[0] != null && frame[0].gameObject.activeSelf;
            if (toastUntil > 0f && Time.realtimeSinceStartup > toastUntil)
            {
                toastUntil = 0f;
                if (toast != null) toast.gameObject.SetActive(false);
            }
        }

        static Texture2D atlas;
        public static Texture2D Atlas { get { if (atlas == null) atlas = Picture("atlas.png"); return atlas; } }
        static Texture2D Picture(string name)
        {
            using (Stream s = Assembly.GetExecutingAssembly().GetManifestResourceStream(name))
            {
                byte[] b = new byte[(int)s.Length];
                int n = 0;
                while (n < b.Length) n += s.Read(b, n, b.Length - n);
                Texture2D t = new Texture2D(4, 4, TextureFormat.RGBA32, false);
                t.LoadImage(b);
                t.wrapMode = TextureWrapMode.Clamp;
                Obj.DontDestroyOnLoad(t);
                return t;
            }
        }
        public const int GITHUB = 13, PAD = 14, UNLOCK = 15, LOCK = 16;
        // cells of mod/atlas.png (scripts/make_mod_atlas.py), 8 x 4
        public static Rect Cell(int i) { return new Rect((i % 8) / 8f, 0.75f - (i / 8) * 0.25f, 1f / 8f, 0.25f); }
    }

    // ---- the CONTROLS page -----------------------------------------------

    internal static class Page
    {
        static GameObject go;
        public static bool TouchArmed;                // the finger that opened it is up
        public static bool IsOpen { get { return go != null; } }

        // atlas cells
        const int CROSS = 0, CIRCLE = 1, SQUARE = 2, TRIANGLE = 3, L = 4, R = 5, STICK = 6, SELECT = 7,
                  DPAD_LR = 8, DPAD_UP = 9, DPAD_DOWN = 10, START = 11, DPAD = 12;

        public static void Close() { if (go != null) { Obj.Destroy(go); go = null; } }

        public static void Open()
        {
            Close();
            Nav.Hide();
            TouchArmed = false;
            go = NGUITools.AddChild(Overlay.Panel);
            go.layer = Overlay.LAYER;
            Overlay.Box(go, 0f, 0f, 960, 544, new Color(0f, 0f, 0f, 0.88f), 20);
            Overlay.Label(go, "CONTROLS", -440f, 232f, 32, UIWidget.Pivot.Left, Color.white, 22);
            Overlay.Box(go, 0f, 204f, 880, 2, new Color(1f, 1f, 1f, 0.6f), 21);

            Head(-440f, 180f, "DRIVING");
            float y = 146f;
            Row(-440f, ref y, "STEER", STICK, DPAD_LR);
            Row(-440f, ref y, "GAS", R, CROSS);
            Row(-440f, ref y, "BRAKE / REVERSE", L, SQUARE);
            Row(-440f, ref y, "HANDBRAKE", TRIANGLE, -1);
            Row(-440f, ref y, "RESET CAR", CIRCLE, -1);
            Row(-440f, ref y, "LIGHTS", DPAD_UP, -1);
            Row(-440f, ref y, "HORN", DPAD_DOWN, -1);
            Row(-440f, ref y, "LOOK AROUND (RIGHT STICK)", STICK, -1);
            Row(-440f, ref y, "CHANGE CAMERA", SELECT, -1);
            Row(-440f, ref y, "SHOW / HIDE BUTTONS (HOLD)", SELECT, -1);

            Head(60f, 180f, "MENUS");
            y = 146f;
            Row(60f, ref y, "MOVE", DPAD, STICK);
            Row(60f, ref y, "SELECT", CROSS, -1);
            Row(60f, ref y, "BACK", CIRCLE, -1);
            Row(60f, ref y, "PAUSE / CONTINUE", START, -1);

            Overlay.Image(go, Overlay.Atlas, Overlay.Cell(CIRCLE), 330f, -246f, 32, 32, Color.white, 22);
            Overlay.Label(go, "BACK", 354f, -246f, 18, UIWidget.Pivot.Left, Color.white, 22);
        }

        static void Head(float x, float y, string s)
        {
            Overlay.Label(go, s, x, y, 18, UIWidget.Pivot.Left, new Color(1f, 0.75f, 0.1f, 1f), 22);
        }

        static void Row(float x, ref float y, string s, int a, int b)
        {
            Overlay.Image(go, Overlay.Atlas, Overlay.Cell(a), x + 18f, y, 36, 36, Color.white, 22);
            if (b >= 0) Overlay.Image(go, Overlay.Atlas, Overlay.Cell(b), x + 58f, y, 36, 36, Color.white, 22);
            Overlay.Label(go, s, x + 92f, y, 18, UIWidget.Pivot.Left, Color.white, 22);
            y -= 41f;
        }
    }
}
