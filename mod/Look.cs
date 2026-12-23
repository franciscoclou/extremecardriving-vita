// The right stick turns the view while driving, on top of the game's own
// camera, the way GTA V and VI do it: the stick orbits the camera around the
// car; the view stays where it was left while the car stands still; once the
// stick has been let go for a moment and the car moves, it swings back
// behind the car, faster at speed.
//
// The game's chase camera (VehicleCamera.Update, on the camera of
// CarCameras.FixedCameras[0]) keeps its state in its own transform: every
// frame it smooths the transform's yaw and pitch towards the car's. Update
// below replaces it. It does the same sums on angles kept here (baseYaw,
// basePitch) and adds the stick's (yaw, pitch) only when it writes the
// transform. With the stick's at zero the result is the original's.
//
// The other cameras are fixed to the car; there the stick turns the head.
using System;
using System.Reflection;
using UnityEngine;
using Obj = UnityEngine.Object;

namespace ECD
{
    internal static class Look
    {
        const float DEAD = 0.18f, CURVE = 1.7f, CROSS = 0.12f;      // stick: dead zone, response
        const float YAW_SPEED = 180f, PITCH_SPEED = 90f; // degrees/s at full tilt
        const float ACCEL = 0.07f;                   // s to reach the stick's speed
        const float DELAY = 1f;                      // s after letting go
        const float BACK_SLOW = 0.7f, BACK_FAST = 0.35f; // smoothing time of the way back
        const float LOWEST = -12f, HIGHEST = 55f;    // pitch of the chase camera
        const float HEAD_YAW = 130f, HEAD_UP = -35f, HEAD_DOWN = 30f;  // fixed cameras

        // what the stick has added, degrees
        static float yaw, pitch, vYaw, vPitch, backYaw, backPitch;
        static float rateX, rateY, accX, accY;       // the stick's speed, smoothed
        static float idle;                           // s since the stick was let go
        static bool active { get { return yaw != 0f || pitch != 0f; } }
        static bool held { get { return rateX != 0f || rateY != 0f; } }

        static float minPitch, maxPitch, maxYaw;     // for the camera in use
        static CarCameras cams;
        static Camera current;
        static Transform head; static Quaternion headBase;   // a turned fixed camera
        static Rigidbody body;

        public static void Hook()
        {
            const BindingFlags f = BindingFlags.Instance | BindingFlags.Static | BindingFlags.Public | BindingFlags.NonPublic;
            if (Native.Detour(typeof(VehicleCamera).GetMethod("Update", f).MethodHandle.Value,
                              typeof(Look).GetMethod("Update", f).MethodHandle.Value) != 0) Native.Log("no hook for VehicleCamera.Update");
        }

        public static void Reset()
        {
            Center();
            cams = null; current = null; body = null; me_ = null; solid = 0;
        }

        static void Center()
        {
            if (head != null) head.localRotation = headBase;
            head = null;
            yaw = pitch = backYaw = backPitch = rateX = rateY = accX = accY = 0f;
            idle = DELAY;
        }

        // Once per frame before the game's own scripts. rx, ry: 0..255
        public static void Frame(Manager m, int rx, int ry)
        {
            GameLogic g = m.gameLogic;
            if (g == null || g.currentCar == null || Time.timeScale != 1f) return;
            if (cams == null || cams.transform != g.currentCar)
            {
                cams = g.currentCar.GetComponent<CarCameras>();
                body = g.currentCar.rigidbody;
                Center(); current = null;
                if (cams == null) return;
            }
            if (cams.FixedCameras.Length == 0) return;
            Camera now = cams.Current();
            if (now == null) return;
            if (now != current)
            {
                Center();
                current = now;
                if (now.GetComponent<VehicleCamera>() == null)
                {
                    head = now.transform; headBase = head.localRotation;
                    minPitch = HEAD_UP; maxPitch = HEAD_DOWN; maxYaw = HEAD_YAW;
                }
                else { minPitch = LOWEST - 10f; maxPitch = HIGHEST - 10f; maxYaw = 0f; }
                Native.Log("look: camera " + now.name + (head != null ? " fixed to " + head.parent.name : " chase"));
            }
            Stick(rx, ry, Time.deltaTime);
            if (head != null)
            {
                Vector3 up = head.parent.InverseTransformDirection(g.currentCar.up);
                head.localRotation = active ? Quaternion.AngleAxis(yaw, up) * headBase * Quaternion.Euler(pitch, 0f, 0f) : headBase;
            }
        }

        static void Stick(int rx, int ry, float dt)
        {
            if (dt <= 0f) return;
            float x = Mathf.Clamp((rx - 128) / 127f, -1f, 1f), y = Mathf.Clamp((ry - 128) / 127f, -1f, 1f);
            float ax = Mathf.Abs(x), ay = Mathf.Abs(y);     // a push to the side is rarely level
            x = Mathf.Sign(x) * Mathf.Max(0f, ax - CROSS * ay); y = Mathf.Sign(y) * Mathf.Max(0f, ay - CROSS * ax);
            float r = Mathf.Sqrt(x * x + y * y);
            bool touched = r > DEAD;
            if (touched)
            {
                float s = Mathf.Pow(Mathf.Min(1f, (r - DEAD) / (1f - DEAD)), CURVE) / r;
                x *= s; y *= s;
            }
            else x = y = 0f;
            rateX = Mathf.SmoothDamp(rateX, x * YAW_SPEED, ref accX, ACCEL, Mathf.Infinity, dt);
            rateY = Mathf.SmoothDamp(rateY, y * PITCH_SPEED, ref accY, ACCEL, Mathf.Infinity, dt);
            if (!touched && Mathf.Abs(rateX) < 0.5f && Mathf.Abs(rateY) < 0.5f) rateX = rateY = accX = accY = 0f;

            if (held)
            {
                yaw += rateX * dt;
                pitch = Mathf.Clamp(pitch + rateY * dt, minPitch, maxPitch);   // stick up looks up
                if (maxYaw > 0f) yaw = Mathf.Clamp(yaw, -maxYaw, maxYaw);
                else yaw = Mathf.DeltaAngle(0f, yaw);                          // the short way back
                backYaw = backPitch = 0f;
            }
            if (touched) { idle = 0f; return; }
            idle += dt;
            if (!active || idle < DELAY || body == null) return;

            float speed = body.velocity.magnitude;
            float go = dt * Mathf.InverseLerp(0.5f, 3f, speed);
            if (go <= 0f) return;                                              // standing: stays
            float time = Mathf.Lerp(BACK_SLOW, BACK_FAST, speed / 20f);
            yaw = Mathf.SmoothDamp(yaw, 0f, ref backYaw, time, Mathf.Infinity, go);
            pitch = Mathf.SmoothDamp(pitch, 0f, ref backPitch, time, Mathf.Infinity, go);
            if (Mathf.Abs(yaw) < 0.05f && Mathf.Abs(pitch) < 0.05f) yaw = pitch = backYaw = backPitch = 0f;
        }

        // ---- the chase camera, in place of VehicleCamera.Update

        static VehicleCamera me_;
        static Transform tr, target; static Rigidbody targetBody;
        static float baseYaw, basePitch;
        static Quaternion written;                   // the rotation we left
        static bool wasManual, manualBackwards;
        static float near;                           // how much a wall takes off the distance
        static float height0, shaking; static bool shakes;
        static int solid;

        static void Update(VehicleCamera me)
        {
            if (Time.timeScale != 1f) return;
            if (me != me_)
            {
                me_ = me; tr = me.transform; target = null;
                near = 0f; vYaw = vPitch = 0f;
                written = new Quaternion(0f, 0f, 0f, 0f);
                SpeedFeedback sf = me.GetComponent<SpeedFeedback>();
                shakes = false;
                if (sf != null)
                {
                    height0 = (float)typeof(SpeedFeedback).GetField("originalHeight", BindingFlags.Instance | BindingFlags.NonPublic).GetValue(sf);
                    shaking = sf.verticalShaking;
                    shakes = height0 > 0f;           // 0: its Start has not run yet
                    if (!shakes) me_ = null;         // ask again next frame
                }
            }
            if (target != me.target) { target = me.target; targetBody = target != null ? target.GetComponent<Rigidbody>() : null; }
            if (target == null) return;
            // Moved by someone else (photo mode, a cut scene): go on from there.
            if (Mathf.Abs(Quaternion.Dot(tr.rotation, written)) < 0.99999f)
            {
                Vector3 e = tr.eulerAngles;
                basePitch = e.x; baseYaw = e.y;
            }

            // The original's sums. The camera follows where the car goes, so
            // it turns round when the car reverses.
            float heading = target.eulerAngles.y;
            bool manual = active || held;
            if (targetBody != null)
            {
                Vector3 v = targetBody.velocity;
                bool moving = v.sqrMagnitude > 1f;
                v.y = 0f;
                Vector3 fwd = target.forward;
                bool backwards = moving && Vector3.Dot(fwd, v) < 0f;
                if (!manual || !wasManual) manualBackwards = backwards;
                // ... but not while the player is looking somewhere.
                bool turned = manual && moving && backwards != manualBackwards;
                if (turned && idle >= DELAY)
                {
                    // On the way back: turn the game's angle round at once and
                    // take it off the stick's, so that the view does not jump
                    // and goes the short way.
                    baseYaw += 180f; yaw = Mathf.DeltaAngle(180f, yaw); vYaw = 0f;
                    manualBackwards = backwards; turned = false;
                }
                if (turned) heading += manualBackwards ? 180f : 0f;
                else if (moving) heading += Vector3.Angle(fwd, v) * Mathf.Sign(Vector3.Dot(fwd, v));
            }
            wasManual = manual;
            baseYaw = Mathf.SmoothDampAngle(baseYaw, heading, ref vYaw, me.smooth);
            float want = me.xAngle;
            if (me.xSmooth > 0f)
            {
                basePitch = Mathf.SmoothDampAngle(basePitch, target.eulerAngles.x + want, ref vPitch, me.xSmooth);
                basePitch = Mathf.Clamp(basePitch, want / 2f, want * 1.5f);
            }
            else basePitch = want;

            float h = me.height, dist = me.distance;
            // SpeedFeedback raises the camera by its pitch: by the game's, not the stick's.
            if (manual && shakes)
                h = Mathf.Clamp(height0 - shaking + basePitch / want * shaking, 0f, height0 + shaking);
            Quaternion q = Quaternion.Euler(basePitch + pitch, baseYaw + yaw, 0f);
            Vector3 pivot = target.position + Vector3.up * h, back = q * -Vector3.forward;
            if (manual || near > 0f) dist -= Wall(pivot, back, dist, manual);
            tr.rotation = q;
            tr.position = pivot + back * dist;
            written = tr.rotation;
        }

        // The game's camera never meets a wall, being behind the car. Ours can:
        // it comes closer at once and goes back slowly.
        static float Wall(Vector3 pivot, Vector3 back, float dist, bool manual)
        {
            const float MARGIN = 0.35f;
            float take = 0f;
            RaycastHit hit;
            if (solid == 0) solid = Solid();
            if (manual)
            {
                // Past the trigger zones (challenges, doors), which rays also hit
                float from = 0f, reach = dist + MARGIN;
                for (int i = 0; i < 4 && Physics.Raycast(pivot + back * from, back, out hit, reach - from, solid); i++)
                {
                    from += hit.distance;
                    if (!hit.collider.isTrigger) { take = Mathf.Max(0f, dist - Mathf.Max(0.8f, from - MARGIN)); break; }
                    from += 0.01f;
                }
            }
            if (take >= near) near = take;
            else
            {
                near = Mathf.Lerp(near, take, Mathf.Min(1f, 4f * Time.deltaTime));
                if (near < 0.01f) near = 0f;
            }
            return near;
        }

        // The ground and the buildings, not the traffic
        static int Solid() { return LayerMask.GetMask("Default", "Soils", "Building"); }
    }
}
