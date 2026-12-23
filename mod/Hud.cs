// Holding Select hides the on-screen driving controls (game/pad.c keeps the
// choice); this keeps them hidden. The game brings some back by itself: the
// reset button and the lights around a challenge, the arrows or the wheel
// when the steering is changed, everything in a new scene. So they are
// switched off again before every frame, and showing them goes by what the
// game would show now, not by what was there when they were hidden.
using System.Collections.Generic;
using UnityEngine;
using F = GUIGameButton.GameButtonFunction;
using Obj = UnityEngine.Object;

namespace ECD
{
    internal static class Hud
    {
        static GUIGameLogic gui;                     // the HUD the list belongs to
        static bool hidden;
        static readonly List<GameObject> others = new List<GameObject>();   // buttons without rules of their own

        public static void Reset() { gui = null; hidden = false; others.Clear(); }

        // Pause, ABS/ESP/TC and repair have no button on the pad: they stay.
        static bool Covered(F f)
        {
            return f == F.NextCamera || f == F.Gas || f == F.Brake || f == F.Handbrake ||
                   f == F.DirLeft || f == F.DirRight || f == F.PlayHorn || f == F.SwitchCarLights;
        }

        // Time trials and crash challenges: the game's own reset button is
        // then the one that goes back to the last checkpoint.
        public static bool CheckpointReset(Manager m)
        {
            if (m.gameLogic == null || !m.gameLogic.challangeInProgress || m.challangeModeManager == null) return false;
            Challange c = m.challangeModeManager.GetChallangeInActivationZone();
            return c != null && (c.key == ChallangeKey.Trial || c.key == ChallangeKey.Crashable);
        }

        static void Set(GameObject go, bool on) { if (go != null && go.activeSelf != on) go.SetActive(on); }
        static void Set(Component c, bool on) { if (c != null) Set(c.gameObject, on); }

        // While driving, before each of the game's frames
        public static void Tick(Manager m)
        {
            GUIGameLogic g = m.guiGameLogic;
            if (g != gui) { Reset(); gui = g; }
            if (g == null) return;                   // the loading screen
            GUIChallangeMode c = m.guiChallangeModeLogic;
            if (Native.HudHidden() != 0)
            {
                if (!hidden)
                {
                    hidden = true;
                    others.Clear();
                    foreach (Obj o in Obj.FindObjectsOfType(typeof(GUIGameButton)))
                    {
                        GUIGameButton b = (GUIGameButton)o;
                        if (Covered(b.function) && (g.btLights == null || b.gameObject != g.btLights.gameObject)) others.Add(b.gameObject);
                    }
                    Native.Log("hud: hidden, " + others.Count + " buttons");
                }
                foreach (GameObject go in others) Set(go, false);
                Set(g.arrows, false); Set(g.steeringWheel, false); Set(g.btLights, false); Set(g.btResetCar, false);
                if (c != null) Set(c.btResetCar, false);
            }
            else if (hidden)
            {
                hidden = false;
                foreach (GameObject go in others) Set(go, true);
                others.Clear();
                bool checkpoint = CheckpointReset(m);
                Set(g.arrows, m.controls == Manager.Controls.Buttons);
                Set(g.steeringWheel, m.controls == Manager.Controls.Wheel);
                Set(g.btLights, m.gameLogic == null || !m.gameLogic.challangeInProgress);
                Set(g.btResetCar, !checkpoint);
                if (c != null) Set(c.btResetCar, checkpoint);
                Native.Log("hud: shown");
            }
        }
    }
}
