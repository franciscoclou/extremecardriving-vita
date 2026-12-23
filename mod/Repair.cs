// The car repair (wrench button), faster. The game takes about two seconds
// to pull every vertex of every body part back into place, and for that it
// reads, moves and writes all of them each frame, dented or not: ~40 ms a
// frame. Here each part is read once, only its dented vertices move, and the
// parts take turns, each catching up on the time since its last turn, so the
// repair looks and lasts the same. (CarDamage.Repair of 4.17.6.)
// RecalculateNormals over a whole part was most of what remained: the normals
// of the repaired part are worked out while the level loads, and the dented
// ones turn towards them as the dent closes.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Reflection;
using UnityEngine;
using Obj = UnityEngine.Object;

namespace ECD
{
    internal static class Repair
    {
        const BindingFlags ANY = BindingFlags.Instance | BindingFlags.Static | BindingFlags.Public | BindingFlags.NonPublic;
        const double BUDGET = 1.0;            // ms per frame; at least one part is done

        class Part
        {
            public Mesh mesh; public Vector3[] home, now;
            public int[] moved; public int n;   // the vertices still out of place
            public Vector3[] homeN, nowN, dentN; // normals; dentN: those of turned[], when read
            public int[] turned; public int nt; public float deepest;
            public float since;                 // seconds not yet applied
            public bool read, done;
        }

        class Car
        {
            public CarDamage c; public CarVisuals visuals;
            public Part[] parts; public int turn;
            public Mesh[] colliders;            // as the car came, before any dent
            public bool active, fresh; public int nextCollider;
            public int frames, verts; public double worst, total;
        }

        static readonly List<Car> cars = new List<Car>();
        static readonly Stopwatch clock = new Stopwatch();
        static readonly FieldInfo doBounce = typeof(CarDamage).GetField("m_doBounce", ANY);

        static object F(CarDamage c, string name) { return typeof(CarDamage).GetField(name, ANY).GetValue(c); }

        public static void Hook()
        {
            if (Native.Detour(typeof(CarDamage).GetMethod("Repair", ANY).MethodHandle.Value,
                              typeof(Repair).GetMethod("Step", ANY).MethodHandle.Value) != 0) Native.Log("no hook for CarDamage.Repair");
        }

        public static void Reset() { for (int i = cars.Count - 1; i >= 0; i--) if (cars[i].c == null) cars.RemoveAt(i); }

        // Seen for the first time, before it can have hit anything: keep its
        // collision meshes. A dent replaces them by nameless copies.
        static Transform watched;
        public static void Watch(Transform car)
        {
            if ((object)car == (object)watched) return;
            watched = car;
            CarDamage c = car != null ? car.GetComponent<CarDamage>() : null;
            if (c == null) return;
            foreach (string s in new string[] { "Step", "Begin", "Reread", "Move", "Finish" })
                typeof(Repair).GetMethod(s, ANY).MethodHandle.GetFunctionPointer();       // compile now, not at the first repair
            MethodInfo click = typeof(GUIGameButton).GetMethod("OnClick", ANY, null, Type.EmptyTypes, null);
            if (click != null) click.MethodHandle.GetFunctionPointer();    // the wrench is one of these: 24 ms
            Car k = Get(c);
            // no collision mesh was replaced yet: nothing is dented
            k.fresh = k.colliders.Length > 0;
            foreach (Mesh m in k.colliders) if (m == null) k.fresh = false;
            Prepare(k);
        }

        static void Prepare(Car s)
        {
            s.parts = new Part[s.c.DeformMeshes.Length];
            for (int i = 0; i < s.parts.Length; i++)
            {
                Part p = s.parts[i] = new Part();
                p.mesh = s.c.DeformMeshes[i].mesh;
                int n = p.mesh.vertexCount;
                if (s.fresh) { p.home = p.mesh.vertices; HomeNormals(p); }
                p.moved = new int[n]; p.turned = new int[n]; p.dentN = new Vector3[n];
            }
        }

        // What RecalculateNormals gives for the part without dents
        static void HomeNormals(Part p)
        {
            Mesh m = new Mesh();
            m.vertices = p.home; m.triangles = p.mesh.triangles;
            m.RecalculateNormals();
            p.homeN = m.normals;
            Obj.Destroy(m);
        }

        static Car Get(CarDamage c)
        {
            foreach (Car k in cars) if ((object)k.c == (object)c) return k;
            Car s = new Car();
            s.c = c;
            s.visuals = c.GetComponent<CarVisuals>();
            s.colliders = new Mesh[c.DeformColliders.Length];
            for (int i = 0; i < s.colliders.Length; i++)
            {
                Mesh m = c.DeformColliders[i].sharedMesh;
                if (m != null && m.name.Length > 0) s.colliders[i] = m;
            }
            cars.Add(s);
            return s;
        }

        static void Begin(Car s)
        {
            if (s.parts == null) Prepare(s);
            VertexData[] home = (VertexData[])F(s.c, "m_meshData");
            for (int i = 0; i < s.parts.Length; i++) if (s.parts[i].home == null) s.parts[i].home = home[i].permaVerts;
            Reread(s);
            foreach (Part p in s.parts) p.since = 0f;
            s.turn = 0; s.nextCollider = 0; s.active = true;
            s.frames = s.verts = 0; s.worst = s.total = 0.0;
        }

        static void Reread(Car s) { foreach (Part p in s.parts) p.read = p.done = false; s.nextCollider = 0; }

        // In place of CarDamage.Repair, which Update calls while repairing
        static bool Step(CarDamage c, float dt)
        {
            Car s = Get(c);
            clock.Reset(); clock.Start();
            if (!s.active) Begin(s);
            // a new hit this frame: the game has just dented the meshes again
            else if (s.visuals.localImpactVelocity.sqrMagnitude > c.minForce * c.minForce ||
                     s.visuals.localDragVelocityDiscrete.sqrMagnitude > c.minForce * c.minForce) Reread(s);

            bool all = true;
            foreach (Part p in s.parts) if (!p.done) { p.since += dt; all = false; }
            bool finished = false;
            if (all) finished = Finish(s);
            else for (int k = 0; k < s.parts.Length; k++)
            {
                Part p = s.parts[s.turn];
                s.turn = (s.turn + 1) % s.parts.Length;
                if (p.done) continue;
                Move(s, p);
                if (clock.Elapsed.TotalMilliseconds > BUDGET) break;
            }

            double ms = clock.Elapsed.TotalMilliseconds;
            s.frames++; s.total += ms; if (ms > s.worst) s.worst = ms;
            if (finished)
            {
                s.active = false;
                doBounce.SetValue(c, false);
                Native.Log("repair: " + s.parts.Length + " parts, " + s.verts + " dented vertices of " + All(s) + ", " + s.colliders.Length + " colliders, " +
                           s.frames + " frames, " + (s.total / s.frames).ToString("0.0") + " ms each, worst " + s.worst.ToString("0.0"));
            }
            return finished;
        }

        static int All(Car s) { int n = 0; foreach (Part p in s.parts) n += p.moved.Length; return n; }

        static void Move(Car s, Part p)
        {
            if (!p.read)
            {
                p.read = true; p.n = 0;
                Vector3[] a = p.now = p.mesh.vertices, h = p.home;
                for (int i = 0; i < a.Length; i++)
                    if (a[i].x != h[i].x || a[i].y != h[i].y || a[i].z != h[i].z) p.moved[p.n++] = i;
                s.verts += p.n;
                if (p.n == 0) { p.done = true; p.now = null; return; }
                if (p.homeN == null) HomeNormals(p);
                Vector3[] nn = p.nowN = p.mesh.normals, hn = p.homeN;
                p.nt = 0;
                for (int i = 0; i < nn.Length; i++)
                    if (nn[i].x != hn[i].x || nn[i].y != hn[i].y || nn[i].z != hn[i].z) { p.dentN[p.nt] = nn[i]; p.turned[p.nt++] = i; }
                p.deepest = 0f;
            }
            float step = s.c.bounceSpeed * p.since, near = s.c.bounceThreshold;
            p.since = 0f;
            int left = 0; float deep = 0f, was = 0f;
            Vector3[] v = p.now, o = p.home; int[] m = p.moved;
            for (int k = 0; k < p.n; k++)
            {
                int i = m[k];
                float x = o[i].x - v[i].x, y = o[i].y - v[i].y, z = o[i].z - v[i].z;
                float d = (float)Math.Sqrt(x * x + y * y + z * z);
                if (d > was) was = d;
                if (d - step < near) { v[i] = o[i]; continue; }
                if (d - step > deep) deep = d - step;
                float f = step / d;
                v[i].x += x * f; v[i].y += y * f; v[i].z += z * f;
                m[left++] = i;
            }
            p.n = left;
            p.mesh.vertices = v;
            if (p.deepest == 0f) p.deepest = was;
            float q = deep / p.deepest;          // 1: as dented, 0: repaired
            Vector3[] w = p.nowN, to = p.homeN, from = p.dentN;
            for (int k = 0; k < p.nt; k++)
            {
                int i = p.turned[k];
                float x = to[i].x + (from[k].x - to[i].x) * q, y = to[i].y + (from[k].y - to[i].y) * q, z = to[i].z + (from[k].z - to[i].z) * q;
                float l = x * x + y * y + z * z;
                if (l < 0.0001f) { w[i] = to[i]; continue; }
                l = 1f / (float)Math.Sqrt(l);
                w[i].x = x * l; w[i].y = y * l; w[i].z = z * l;
            }
            p.mesh.normals = w;
            if (left == 0) { p.mesh.RecalculateBounds(); p.done = true; p.now = p.nowN = null; }
        }

        // Doors and mirrors, then one collision mesh per frame
        static bool Finish(Car s)
        {
            CarDamage c = s.c;
            if (s.nextCollider == 0)
            {
                Vector3[] at = (Vector3[])F(c, "m_permaNodes"); Quaternion[] rot = (Quaternion[])F(c, "m_permaNodeAngles");
                for (int i = 0; i < c.DeformNodes.Length; i++) { c.DeformNodes[i].localPosition = at[i]; c.DeformNodes[i].localRotation = rot[i]; }
            }
            if (s.nextCollider < c.DeformColliders.Length)
            {
                int i = s.nextCollider++;
                Mesh old = c.DeformColliders[i].sharedMesh;
                if (s.colliders[i] == null)
                {
                    Mesh n = new Mesh();
                    n.name = "ECDS collider";
                    n.vertices = ((VertexData[])F(c, "m_colliderData"))[i].permaVerts;
                    n.triangles = old.triangles;
                    n.RecalculateNormals(); n.RecalculateBounds();
                    s.colliders[i] = n;
                }
                if (old != s.colliders[i])
                {
                    Vector3 centre = c.rigidbody.centerOfMass;
                    c.DeformColliders[i].sharedMesh = s.colliders[i];
                    c.rigidbody.centerOfMass = centre;
                    if (old != null && old.name.Length == 0) Obj.Destroy(old);
                }
            }
            return s.nextCollider >= c.DeformColliders.Length;
        }
    }
}
