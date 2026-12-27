#include "helper/presentation.hpp"
#include <functional>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <opencv2/objdetect/face.hpp>
#include <cmath>
#include <iostream>
#include <string>
#include <vector>

static cv::Mat canonical;
static facelogon::Landmarks5 base;

struct Case {
    std::string name;
    int kind = 0; // 0 static, 1 blink, 2 smile
    float amount = 1.f;
    int interval = 50;
    int duration = 2;
    float scale = 1.f;
    float light = 1.f;
    float jitter = 0.f;
    bool glasses = false;
    bool move = false;
    bool noise = false;
    bool gradient = false;
    bool asymmetric = false;
    int start = 4;
};

static cv::Mat Expression(int kind, float amount, bool asymmetric) {
    if (kind == 0 || amount <= 0) return canonical.clone();
    cv::Mat mx(canonical.size(), CV_32F), my(canonical.size(), CV_32F);
    const float my0 = (base.p[3].y + base.p[4].y) * .5f;
    const float mx0 = (base.p[3].x + base.p[4].x) * .5f;
    for (int y=0; y<canonical.rows; ++y) for(int x=0; x<canonical.cols; ++x) {
        float sx=static_cast<float>(x), sy=static_cast<float>(y);
        if(kind==1 || kind==3) {
            for(int e=0;e<2;++e) {
                if(kind==3 && e==1) continue;
                float dx=(x-base.p[e].x)/23.f;
                float dy=(y-base.p[e].y)/15.f;
                float w=std::exp(-.5f*(dx*dx*dx*dx + dy*dy*dy*dy));
                float a=amount*(asymmetric && e==1 ? .65f : 1.f);
                // Compress the eye vertically around its center.
                sy += (y-base.p[e].y) * w * a * 1.8f;
            }
        } else if(kind==2) {
            float dx=(x-mx0)/65.f, dy=(y-my0)/30.f;
            float w=std::exp(-.5f*(dx*dx*dx*dx+dy*dy*dy*dy));
            float side=std::tanh((x-mx0)/25.f);
            sx -= side * 9.f * amount * w;
            sy += 10.f * amount * w * std::min(1.f,std::fabs((x-mx0)/35.f));
        }
        mx.at<float>(y,x)=sx; my.at<float>(y,x)=sy;
    }
    cv::Mat out;
    cv::remap(canonical,out,mx,my,cv::INTER_LINEAR,cv::BORDER_REPLICATE);
    return out;
}

void RunFacialSequenceTests(const cv::Mat& image, const cv::Mat& face,
                            const std::function<void(bool, const std::string&)>& check) {
    cv::Mat im=image.clone();
    if(im.empty()) return;
        cv::Mat faces=face.clone();
    if(faces.empty()) return;
    cv::Point2f a(faces.at<float>(0,4),faces.at<float>(0,5)), b(faces.at<float>(0,6),faces.at<float>(0,7));
    if(b.x<a.x) std::swap(a,b);
    float d=static_cast<float>(cv::norm(b-a));
    cv::Point2f u=(b-a)*(1.f/d), v(-u.y,u.x), mid=(a+b)*.5f;
    float s=80.f/d;
    cv::Mat t=(cv::Mat_<double>(2,3)<<u.x*s,u.y*s,320-(u.x*mid.x+u.y*mid.y)*s,
                                  v.x*s,v.y*s,180-(v.x*mid.x+v.y*mid.y)*s);
    cv::warpAffine(im,canonical,t,cv::Size(640,480),cv::INTER_LINEAR,cv::BORDER_REPLICATE);
    cv::cvtColor(canonical,canonical,cv::COLOR_BGR2GRAY);
    for(int k=0;k<5;++k){
        float x=faces.at<float>(0,4+2*k), y=faces.at<float>(0,5+2*k);
        base.p[k].x=static_cast<float>(t.at<double>(0,0)*x+t.at<double>(0,1)*y+t.at<double>(0,2));
        base.p[k].y=static_cast<float>(t.at<double>(1,0)*x+t.at<double>(1,1)*y+t.at<double>(1,2));
    }
    if(base.p[0].x>base.p[1].x) std::swap(base.p[0],base.p[1]);
    if(base.p[3].x>base.p[4].x) std::swap(base.p[3],base.p[4]);

    std::vector<Case> cases;
    auto add=[&](std::string n,int kind){Case c;c.name=n;c.kind=kind;cases.push_back(c);return &cases.back();};
    add("static",0);
    add("full blink",1);
    add("partial blink",1)->amount=.55f;
    add("asymmetric blink",1)->asymmetric=true;
    add("smile",2);
    add("subtle smile",2)->amount=.55f;
    for(int kind=1;kind<=2;++kind){
        std::string p=kind==1?"blink ":"smile ";
        {auto c=add(p+"landmark jitter",kind);c->jitter=5.f;}
        {auto c=add(p+"low light",kind);c->light=.28f;c->noise=true;}
        {auto c=add(p+"glasses",kind);c->glasses=true;c->amount=.7f;}
        {auto c=add(p+"far",kind);c->scale=.4f;c->jitter=1.5f;}
        {auto c=add(p+"close",kind);c->scale=2.f;c->jitter=8.f;}
        {auto c=add(p+"moving",kind);c->move=true;c->jitter=3.f;}
        {auto c=add(p+"lighting change",kind);c->gradient=true;}
        {auto c=add(p+"early",kind);c->start=1;c->duration=1;}
    }
    {auto c=add("blink low fps",1);c->interval=250;c->duration=1;}
    {auto c=add("smile low fps",2);c->interval=250;c->duration=2;}
    {auto c=add("smile brief",2);c->interval=120;c->duration=2;}
    {auto c=add("static jitter",0);c->jitter=5.f;}
    {auto c=add("static moving",0);c->move=true;c->jitter=3.f;}
    {auto c=add("static low light noise",0);c->light=.28f;c->noise=true;}
    {auto c=add("static lighting change",0);c->gradient=true;}
    {auto c=add("static glasses moving",0);c->glasses=true;c->move=true;c->jitter=3.f;}
    add("wink",3);
    {auto c=add("eyes closed long",1);c->duration=30;}

    for(const auto& c:cases){
        FacialAnalyzer analyzer;
        facelogon::FacialMotionTracker tracker;
        cv::RNG rng(7);
        int n=c.name=="eyes closed long"?40:16;
        for(int i=0;i<n;++i){
            bool active=i>=c.start && i<c.start+c.duration;
            if(c.kind==2) active=i>=c.start && i<c.start+((c.name=="smile low fps" || c.name=="smile brief") ? 2 : 4);
            cv::Mat src=Expression(active?c.kind:0,active?c.amount:0,c.asymmetric);
            if(c.glasses){
                for(int e=0;e<2;++e){
                    cv::Point center(cvRound(base.p[e].x),cvRound(base.p[e].y));
                    cv::rectangle(src,cv::Rect(center.x-30,center.y-20,60,40),cv::Scalar(35),3);
                    cv::ellipse(src,center+cv::Point(12,-8),cv::Size(6,3),0,0,360,cv::Scalar(235),cv::FILLED);
                }
            }
            float angle=c.move?static_cast<float>(std::sin(i*.7)*6):0.f;
            cv::Mat m=cv::getRotationMatrix2D(cv::Point2f(320,220),angle,c.scale);
            if(c.move){m.at<double>(0,2)+=std::sin(i*.8)*18;m.at<double>(1,2)+=std::cos(i*.6)*10;}
            cv::Mat frame;
            cv::warpAffine(src,frame,m,src.size(),cv::INTER_LINEAR,cv::BORDER_REPLICATE);
            frame.convertTo(frame,CV_8U,c.light,0);
            if(c.gradient){
                for(int y=0;y<frame.rows;++y)for(int x=0;x<frame.cols;++x){
                    float f=1.f+.12f*std::sin(i*.65f)+.10f*std::sin(i*.4f)*(x/640.f-.5f);
                    frame.at<unsigned char>(y,x)=cv::saturate_cast<unsigned char>(frame.at<unsigned char>(y,x)*f);
                }
            }
            if(c.noise){
                cv::Mat noise(frame.size(),CV_16S), wide;
                rng.fill(noise,cv::RNG::NORMAL,0,1.5);
                frame.convertTo(wide,CV_16S);wide+=noise;wide.convertTo(frame,CV_8U);
            }
            facelogon::Landmarks5 marks;
            for(int k=0;k<5;++k){
                float x=base.p[k].x,y=base.p[k].y;
                if(active && (c.kind==1) && k<2) y+=1.5f*c.amount;
                if(active && c.kind==2 && k>=3){x+=(k==3?-1.f:1.f)*8.f*c.amount;y-=8.f*c.amount;}
                marks.p[k].x=static_cast<float>(m.at<double>(0,0)*x+m.at<double>(0,1)*y+m.at<double>(0,2));
                marks.p[k].y=static_cast<float>(m.at<double>(1,0)*x+m.at<double>(1,1)*y+m.at<double>(1,2));
                if(c.jitter>0){
                    marks.p[k].x+=static_cast<float>(rng.uniform(-c.jitter,c.jitter));
                    marks.p[k].y+=static_cast<float>(rng.uniform(-c.jitter,c.jitter));
                }
            }
            auto sample=analyzer.analyze(frame,marks,static_cast<std::int64_t>(i)*c.interval);
            tracker.add(sample,static_cast<std::int64_t>(i)*c.interval);
        }
        bool negativeCase=c.kind==0||c.kind==3||c.name=="eyes closed long";
        bool ok=negativeCase ? tracker.blinks()==0&&tracker.smiles()==0 :
                c.kind==1 ? tracker.blinks()>0 : tracker.smiles()>0;
        check(ok, "facial sequence: " + c.name);
    }
}
