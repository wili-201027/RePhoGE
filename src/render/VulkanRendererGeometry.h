#pragma once

#include "Systems/PortalSystem.h"
#include "physics/Vec3.h"
#include "render/VulkanRendererTypes.h"
#include "world/world.h"
#include "math/Quat.h"

#include <array>
#include <cmath>
#include <vector>

namespace VulkanRendererInternal {

inline constexpr double LIGHTING_GRID_SPACING = 1.0;

float hashUnit(float x, float y, float z = 0.0f);
float cubeRoughness(const Vec3& center);
Vec3 portalPoint(const Portal& portal, double x, double y, double z);
Vec3 reflectVector(const Vec3& value, const Vec3& normal);
Vec3 reflectPoint(
    const Vec3& point,
    const Vec3& planePoint,
    const Vec3& normal);

struct MeshData {
    std::vector<Vertex> room;
    std::vector<Vertex> portals;
    std::vector<Vertex> mirrors;
    std::vector<Vertex> glass;
};

class MeshBuilder {
public:
    void quad(
        std::vector<Vertex>& output,
        const Vec3& a,
        const Vec3& b,
        const Vec3& c,
        const Vec3& d,
        const Vec3& normal,
        const std::array<float, 3>& color,
        float emissive = 0.0f,
        bool subdivide = true,
        float alpha = 1.0f,
        bool wallMaterial = true) {
        const double uLength = distance(a, b);
        const double vLength = distance(a, d);
        const int uSteps = subdivide
            ? std::max(1, static_cast<int>(std::ceil(uLength / LIGHTING_GRID_SPACING)))
            : 1;
        const int vSteps = subdivide
            ? std::max(1, static_cast<int>(std::ceil(vLength / LIGHTING_GRID_SPACING)))
            : 1;
        for (int v = 0; v < vSteps; ++v) {
            for (int u = 0; u < uSteps; ++u) {
                const double u0 = static_cast<double>(u) / uSteps;
                const double u1 = static_cast<double>(u + 1) / uSteps;
                const double v0 = static_cast<double>(v) / vSteps;
                const double v1 = static_cast<double>(v + 1) / vSteps;
                const Vec3 p00 = interpolate(
                    interpolate(a, b, u0), interpolate(d, c, u0), v0);
                const Vec3 p10 = interpolate(
                    interpolate(a, b, u1), interpolate(d, c, u1), v0);
                const Vec3 p11 = interpolate(
                    interpolate(a, b, u1), interpolate(d, c, u1), v1);
                const Vec3 p01 = interpolate(
                    interpolate(a, b, u0), interpolate(d, c, u0), v1);
                vertex(output, p00, normal, color, emissive, alpha, wallMaterial);
                vertex(output, p10, normal, color, emissive, alpha, wallMaterial);
                vertex(output, p11, normal, color, emissive, alpha, wallMaterial);
                vertex(output, p00, normal, color, emissive, alpha, wallMaterial);
                vertex(output, p11, normal, color, emissive, alpha, wallMaterial);
                vertex(output, p01, normal, color, emissive, alpha, wallMaterial);
            }
        }
    }

    void box(
        std::vector<Vertex>& output,
        const Vec3& center,
        const Vec3& size,
        const std::array<float, 3>& color,
        float emissive = 0.0f,
        float metallic = 0.0f,
        double yaw = 0.0) {
        const std::size_t firstVertex = output.size();
        const double x0 = center.x - size.x * 0.5;
        const double x1 = center.x + size.x * 0.5;
        const double y0 = center.y - size.y * 0.5;
        const double y1 = center.y + size.y * 0.5;
        const double z0 = center.z - size.z * 0.5;
        const double z1 = center.z + size.z * 0.5;

        quad(output, Vec3(x0,y0,z1), Vec3(x1,y0,z1), Vec3(x1,y1,z1), Vec3(x0,y1,z1), Vec3(0,0,1), color, emissive, false, 1.0f, false);
        quad(output, Vec3(x1,y0,z0), Vec3(x0,y0,z0), Vec3(x0,y1,z0), Vec3(x1,y1,z0), Vec3(0,0,-1), color, emissive, false, 1.0f, false);
        quad(output, Vec3(x0,y0,z0), Vec3(x0,y0,z1), Vec3(x0,y1,z1), Vec3(x0,y1,z0), Vec3(-1,0,0), color, emissive, false, 1.0f, false);
        quad(output, Vec3(x1,y0,z1), Vec3(x1,y0,z0), Vec3(x1,y1,z0), Vec3(x1,y1,z1), Vec3(1,0,0), color, emissive, false, 1.0f, false);
        quad(output, Vec3(x0,y1,z1), Vec3(x1,y1,z1), Vec3(x1,y1,z0), Vec3(x0,y1,z0), Vec3(0,1,0), color, emissive, false, 1.0f, false);
        quad(output, Vec3(x0,y0,z0), Vec3(x1,y0,z0), Vec3(x1,y0,z1), Vec3(x0,y0,z1), Vec3(0,-1,0), color, emissive, false, 1.0f, false);
        const float roughness = cubeRoughness(center);
        for (std::size_t i = firstVertex; i < output.size(); ++i) {
            const double x = output[i].position[0] - center.x;
            const double z = output[i].position[2] - center.z;
            output[i].position[0] = static_cast<float>(
                center.x + std::cos(yaw) * x + std::sin(yaw) * z);
            output[i].position[2] = static_cast<float>(
                center.z - std::sin(yaw) * x + std::cos(yaw) * z);
            const double nx = output[i].normal[0];
            const double nz = output[i].normal[2];
            output[i].normal[0] = static_cast<float>(
                std::cos(yaw) * nx + std::sin(yaw) * nz);
            output[i].normal[2] = static_cast<float>(
                -std::sin(yaw) * nx + std::cos(yaw) * nz);
            output[i].pbrProperties[0] = roughness;
            output[i].pbrProperties[1] = metallic;
            output[i].pbrProperties[3] = 2.0f;
            output[i].surfaceEffects[0] = 0.035f;
            output[i].surfaceEffects[1] = 1.0f;
            output[i].textureOrigin[0] = static_cast<float>(center.x);
            output[i].textureOrigin[1] = static_cast<float>(center.y);
            output[i].textureOrigin[2] = static_cast<float>(center.z);
        }
    }


    void triangle(
        std::vector<Vertex>& output,const Vec3& a,const Vec3& b,const Vec3& c,
        const std::array<float,3>& color,float emissive=0.0f,float alpha=1.0f) {
        Vec3 n((b.y-a.y)*(c.z-a.z)-(b.z-a.z)*(c.y-a.y),
               (b.z-a.z)*(c.x-a.x)-(b.x-a.x)*(c.z-a.z),
               (b.x-a.x)*(c.y-a.y)-(b.y-a.y)*(c.x-a.x));
        const double magnitude=std::sqrt(n.x*n.x+n.y*n.y+n.z*n.z);
        if(magnitude<1e-12)return;
        n.sclLocal(1.0/magnitude);
        vertex(output,a,n,color,emissive,alpha,false);
        vertex(output,b,n,color,emissive,alpha,false);
        vertex(output,c,n,color,emissive,alpha,false);
    }

    void orientedBox(std::vector<Vertex>& output,const Vec3& center,const Vec3& size,
                     const Quat& orientation,const std::array<float,3>& color) {
        const double x=size.x*0.5,y=size.y*0.5,z=size.z*0.5;
        const auto q=[&](double px,double py,double pz) {
            const Vec3 v=orientation.rotate(Vec3(px,py,pz));
            return Vec3(center.x+v.x,center.y+v.y,center.z+v.z);
        };
        const auto face=[&](Vec3 a,Vec3 b,Vec3 c,Vec3 d,Vec3 n) {
            quad(output,a,b,c,d,orientation.rotate(n),color,0.0f,false,1.0f,false);
        };
        face(q(-x,-y,z),q(x,-y,z),q(x,y,z),q(-x,y,z),Vec3(0,0,1));
        face(q(x,-y,-z),q(-x,-y,-z),q(-x,y,-z),q(x,y,-z),Vec3(0,0,-1));
        face(q(-x,-y,-z),q(-x,-y,z),q(-x,y,z),q(-x,y,-z),Vec3(-1,0,0));
        face(q(x,-y,z),q(x,-y,-z),q(x,y,-z),q(x,y,z),Vec3(1,0,0));
        face(q(-x,y,z),q(x,y,z),q(x,y,-z),q(-x,y,-z),Vec3(0,1,0));
        face(q(-x,-y,-z),q(x,-y,-z),q(x,-y,z),q(-x,-y,z),Vec3(0,-1,0));
    }

    void sphere(std::vector<Vertex>& output,const Vec3& center,double radius,
                const std::array<float,3>& color,int slices=20,int stacks=12) {
        if(!std::isfinite(radius)||radius<=0.0)return;
        slices=std::max(6,slices);stacks=std::max(3,stacks);
        constexpr double pi=3.14159265358979323846;
        const auto point=[&](int lat,int lon) {
            const double phi=pi*static_cast<double>(lat)/stacks;
            const double theta=2.0*pi*static_cast<double>(lon)/slices;
            return Vec3(center.x+radius*std::sin(phi)*std::cos(theta),
                        center.y+radius*std::cos(phi),
                        center.z+radius*std::sin(phi)*std::sin(theta));
        };
        for(int lat=0;lat<stacks;++lat)for(int lon=0;lon<slices;++lon) {
            const Vec3 a=point(lat,lon),b=point(lat,lon+1);
            const Vec3 c=point(lat+1,lon+1),d=point(lat+1,lon);
            triangle(output,a,b,c,color);triangle(output,a,c,d,color);
        }
    }

    void cylinder(std::vector<Vertex>& output,const Vec3& center,double radius,
                  double height,const std::array<float,3>& color,int sides=20) {
        if(radius<=0.0||height<=0.0)return;
        sides=std::max(6,sides);constexpr double pi=3.14159265358979323846;
        const double y0=center.y-height*0.5,y1=center.y+height*0.5;
        for(int i=0;i<sides;++i) {
            const double a=2*pi*i/sides,b=2*pi*(i+1)/sides;
            const Vec3 p0(center.x+radius*std::cos(a),y0,center.z+radius*std::sin(a));
            const Vec3 p1(center.x+radius*std::cos(b),y0,center.z+radius*std::sin(b));
            const Vec3 q0(p0.x,y1,p0.z),q1(p1.x,y1,p1.z);
            triangle(output,p0,p1,q1,color);triangle(output,p0,q1,q0,color);
            triangle(output,Vec3(center.x,y0,center.z),p1,p0,color);
            triangle(output,Vec3(center.x,y1,center.z),q0,q1,color);
        }
    }

    void cone(std::vector<Vertex>& output,const Vec3& center,double radius,
              double height,const std::array<float,3>& color,int sides=20) {
        if(radius<=0.0||height<=0.0)return;
        sides=std::max(6,sides);constexpr double pi=3.14159265358979323846;
        const Vec3 tip(center.x,center.y+height*0.5,center.z);
        const double baseY=center.y-height*0.5;
        for(int i=0;i<sides;++i) {
            const double a=2*pi*i/sides,b=2*pi*(i+1)/sides;
            const Vec3 p0(center.x+radius*std::cos(a),baseY,center.z+radius*std::sin(a));
            const Vec3 p1(center.x+radius*std::cos(b),baseY,center.z+radius*std::sin(b));
            triangle(output,p0,p1,tip,color);
            triangle(output,Vec3(center.x,baseY,center.z),p1,p0,color);
        }
    }

    // Ear-clipping triangulation after projecting a planar polygon onto its
    // dominant plane. Concave simple polygons are supported; invalid/self-
    // intersecting input is rejected rather than emitting overlapping fans.
    void polygon(std::vector<Vertex>& output,const std::vector<Vec3>& points,
                 const std::array<float,3>& color,float emissive=0.0f) {
        const std::size_t n=points.size();if(n<3)return;
        Vec3 normal;
        for(std::size_t i=0;i<n;++i) {
            const Vec3& a=points[i];const Vec3& b=points[(i+1)%n];
            normal.x+=(a.y-b.y)*(a.z+b.z);
            normal.y+=(a.z-b.z)*(a.x+b.x);
            normal.z+=(a.x-b.x)*(a.y+b.y);
        }
        const double ax=std::abs(normal.x),ay=std::abs(normal.y),az=std::abs(normal.z);
        if(std::max(ax,std::max(ay,az))<1e-12)return;
        const int drop=ax>=ay&&ax>=az?0:(ay>=az?1:2);
        const auto coord=[&](const Vec3& v) {
            return drop==0?std::array<double,2>{v.y,v.z}:
                   (drop==1?std::array<double,2>{v.x,v.z}:std::array<double,2>{v.x,v.y});
        };
        std::vector<std::array<double,2>> p; p.reserve(n);
        for(const Vec3& v:points)p.push_back(coord(v));
        const auto cross2=[](const auto& a,const auto& b,const auto& c) {
            return (b[0]-a[0])*(c[1]-a[1])-(b[1]-a[1])*(c[0]-a[0]);
        };
        double area=0.0;
        for(std::size_t i=0;i<n;++i)area+=p[i][0]*p[(i+1)%n][1]-p[(i+1)%n][0]*p[i][1];
        const double winding=area>=0.0?1.0:-1.0;
        std::vector<std::size_t> remaining(n);for(std::size_t i=0;i<n;++i)remaining[i]=i;
        const auto inside=[&](const auto& q,const auto& a,const auto& b,const auto& c) {
            const double e=1e-10;
            return winding*cross2(a,b,q)>=-e&&winding*cross2(b,c,q)>=-e&&winding*cross2(c,a,q)>=-e;
        };
        std::size_t guard=0;
        while(remaining.size()>3&&guard++<n*n) {
            bool clipped=false;
            for(std::size_t i=0;i<remaining.size();++i) {
                const std::size_t ia=remaining[(i+remaining.size()-1)%remaining.size()];
                const std::size_t ib=remaining[i];
                const std::size_t ic=remaining[(i+1)%remaining.size()];
                if(winding*cross2(p[ia],p[ib],p[ic])<=1e-10)continue;
                bool contains=false;
                for(std::size_t candidate:remaining) {
                    if(candidate==ia||candidate==ib||candidate==ic)continue;
                    if(inside(p[candidate],p[ia],p[ib],p[ic])){contains=true;break;}
                }
                if(contains)continue;
                triangle(output,points[ia],points[ib],points[ic],color,emissive);
                remaining.erase(remaining.begin()+static_cast<std::ptrdiff_t>(i));
                clipped=true;break;
            }
            if(!clipped)return;
        }
        if(remaining.size()==3)
            triangle(output,points[remaining[0]],points[remaining[1]],points[remaining[2]],color,emissive);
    }

    void indexedMesh(std::vector<Vertex>& output,const std::vector<Vec3>& points,
                     const std::vector<std::uint32_t>& indices,
                     const std::array<float,3>& color) {
        if(indices.empty()){polygon(output,points,color);return;}
        if(indices.size()%3!=0)return;
        for(std::size_t i=0;i<indices.size();i+=3) {
            if(indices[i]>=points.size()||indices[i+1]>=points.size()||indices[i+2]>=points.size())return;
            triangle(output,points[indices[i]],points[indices[i+1]],points[indices[i+2]],color);
        }
    }

private:
    static double distance(const Vec3& a, const Vec3& b) {
        const double x = b.x - a.x;
        const double y = b.y - a.y;
        const double z = b.z - a.z;
        return std::sqrt(x * x + y * y + z * z);
    }

    static Vec3 interpolate(const Vec3& a, const Vec3& b, double alpha) {
        return Vec3(
            a.x + (b.x - a.x) * alpha,
            a.y + (b.y - a.y) * alpha,
            a.z + (b.z - a.z) * alpha);
    }

    static void vertex(
        std::vector<Vertex>& output,
        const Vec3& position,
        const Vec3& normal,
        const std::array<float, 3>& color,
        float emissive,
        float alpha,
        bool wallMaterial) {
        Vertex value = {};
        value.position[0] = static_cast<float>(position.x);
        value.position[1] = static_cast<float>(position.y);
        value.position[2] = static_cast<float>(position.z);
        value.normal[0] = static_cast<float>(normal.x);
        value.normal[1] = static_cast<float>(normal.y);
        value.normal[2] = static_cast<float>(normal.z);
        value.color[0] = color[0];
        value.color[1] = color[1];
        value.color[2] = color[2];
        value.emissive = emissive;
        value.alpha = alpha;
        value.roomId = -1.0f;
        value.pbrProperties[0] = 0.82f;
        value.pbrProperties[1] = 0.0f;
        value.pbrProperties[2] = 1.0f;
        value.pbrProperties[3] =
            wallMaterial && std::abs(normal.y) < 0.5 ? 1.0f : 0.0f;
        value.surfaceEffects[1] = 1.0f;
        output.push_back(value);
    }
};

MeshData buildWorldSceneMesh(
    const PortalSystem& portals,
    const World& portalWorld,
    const World& lightingWorld);

} // namespace VulkanRendererInternal
